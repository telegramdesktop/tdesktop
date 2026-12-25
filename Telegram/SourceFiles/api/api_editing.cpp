/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_editing.h"

#include "api/api_album_order.h"
#include "api/api_media.h"
#include "api/api_text_entities.h"
#include "apiwrap.h"
#include "base/random.h"
#include "boxes/abstract_box.h" // Ui::show().
#include "core/application.h"
#include "data/business/data_shortcut_messages.h"
#include "data/components/scheduled_messages.h"
#include "data/components/welcome_messages.h"
#include "data/data_document.h"
#include "data/data_file_origin.h"
#include "data/data_histories.h"
#include "data/data_saved_sublist.h"
#include "data/data_session.h"
#include "data/data_todo_list.h"
#include "data/data_web_page.h"
#include "history/view/controls/history_view_compose_media_edit_manager.h"
#include "history/history.h"
#include "history/history_item_components.h"
#include "iv/iv_instance.h"
#include "iv/iv_rich_message_serializer.h"
#include "iv/iv_rich_page.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "mtproto/mtproto_response.h"
#include "ui/boxes/confirm_box.h"

namespace Api {
namespace {

using namespace rpl::details;

template <typename T>
constexpr auto WithId
	= is_callable_plain_v<T, Fn<void()>, mtpRequestId>;
template <typename T>
constexpr auto WithoutId
	= is_callable_plain_v<T, Fn<void()>>;
template <typename T>
constexpr auto WithoutCallback
	= is_callable_plain_v<T>;
template <typename T>
constexpr auto ErrorWithId
	= is_callable_plain_v<T, QString, mtpRequestId>;
template <typename T>
constexpr auto ErrorWithoutId
	= is_callable_plain_v<T, QString>;

[[nodiscard]] auto ComputeEditMessageFlags(
		not_null<HistoryItem*> item,
		const MTPVector<MTPMessageEntity> &sentEntities,
		Data::WebPageDraft webpage,
		SendOptions options,
		bool withMessage,
		bool withMedia,
		bool withRichMessage)
-> MTPmessages_EditMessage::Flags {
	const auto emptyFlag = MTPmessages_EditMessage::Flag(0);
	return emptyFlag
		| (withMessage
			? MTPmessages_EditMessage::Flag::f_message
			: emptyFlag)
		| (withMedia
			? MTPmessages_EditMessage::Flag::f_media
			: emptyFlag)
		| (webpage.removed
			? MTPmessages_EditMessage::Flag::f_no_webpage
			: emptyFlag)
		| (((!webpage.removed && !webpage.url.isEmpty() && webpage.invert)
			|| options.invertCaption)
			? MTPmessages_EditMessage::Flag::f_invert_media
			: emptyFlag)
		| (!sentEntities.v.isEmpty()
			? MTPmessages_EditMessage::Flag::f_entities
			: emptyFlag)
		| (options.scheduled
			? MTPmessages_EditMessage::Flag::f_schedule_date
			: emptyFlag)
		| ((options.scheduled && options.scheduleRepeatPeriod)
			? MTPmessages_EditMessage::Flag::f_schedule_repeat_period
			: emptyFlag)
		| (item->isBusinessShortcut()
			? MTPmessages_EditMessage::Flag::f_quick_reply_shortcut_id
			: emptyFlag)
		| (withRichMessage
			? MTPmessages_EditMessage::Flag::f_rich_message
			: emptyFlag);
}

template <typename DoneCallback, typename FailCallback>
mtpRequestId SuggestMessage(
		not_null<HistoryItem*> item,
		const TextWithEntities &textWithEntities,
		Data::WebPageDraft webpage,
		SendOptions options,
		DoneCallback &&done,
		FailCallback &&fail) {
	Expects(options.suggest.exists);
	Expects(!options.scheduled);

	const auto session = &item->history()->session();
	const auto api = &session->api();

	const auto thread = item->history()->amMonoforumAdmin()
		? item->savedSublist()
		: (Data::Thread*)item->history();
	auto action = SendAction(thread, options);
	action.options.skipComposerCleanup = true;
	action.replyTo = FullReplyTo{
		.messageId = item->fullId(),
		.monoforumPeerId = (item->history()->amMonoforumAdmin()
			? item->sublistPeerId()
			: PeerId()),
	};

	auto message = MessageToSend(std::move(action));
	message.textWithTags = TextWithTags{
		textWithEntities.text,
		TextUtilities::ConvertEntitiesToTextTags(textWithEntities.entities)
	};
	message.webPage = webpage;
	api->sendMessage(std::move(message));

	const auto requestId = -1;
	crl::on_main(session, [=] {
		const auto type = u"MESSAGE_NOT_MODIFIED"_q;
		if constexpr (ErrorWithId<FailCallback>) {
			fail(type, requestId);
		} else if constexpr (ErrorWithoutId<FailCallback>) {
			fail(type);
		} else if constexpr (WithoutCallback<FailCallback>) {
			fail();
		} else {
			t_bad_callback(fail);
		}
	});
	return requestId;
}

template <typename DoneCallback, typename FailCallback>
mtpRequestId SuggestMedia(
		not_null<HistoryItem*> item,
		const TextWithEntities &textWithEntities,
		Data::WebPageDraft webpage,
		SendOptions options,
		DoneCallback &&done,
		FailCallback &&fail,
		std::optional<MTPInputMedia> inputMedia) {
	Expects(options.suggest.exists);
	Expects(!options.scheduled);

	const auto session = &item->history()->session();
	const auto api = &session->api();

	const auto text = textWithEntities.text;
	const auto sentEntities = EntitiesToMTP(
		session,
		textWithEntities.entities,
		ConvertOption::SkipLocal);

	const auto updateRecentStickers = inputMedia
		? Api::HasAttachedStickers(*inputMedia)
		: false;

	const auto emptyFlag = MTPmessages_SendMedia::Flag(0);
	auto replyTo = FullReplyTo{
		.messageId = item->fullId(),
		.monoforumPeerId = (item->history()->amMonoforumAdmin()
			? item->sublistPeerId()
			: PeerId()),
	};
	const auto flags = emptyFlag
		| MTPmessages_SendMedia::Flag::f_reply_to
		| MTPmessages_SendMedia::Flag::f_suggested_post
		| (((!webpage.removed && !webpage.url.isEmpty() && webpage.invert)
			|| options.invertCaption)
			? MTPmessages_SendMedia::Flag::f_invert_media
			: emptyFlag)
		| (!sentEntities.v.isEmpty()
			? MTPmessages_SendMedia::Flag::f_entities
			: emptyFlag)
		| (options.starsApproved
			? MTPmessages_SendMedia::Flag::f_allow_paid_stars
			: emptyFlag);
	const auto randomId = base::RandomValue<uint64>();
	return api->request(MTPmessages_SendMedia(
		MTP_flags(flags),
		item->history()->peer->input(),
		ReplyToForMTP(item->history(), replyTo),
		inputMedia.value_or(Data::WebPageForMTP(webpage, text.isEmpty())),
		MTP_string(text),
		MTPVector<MTPTranscriptionTimestamp>(), // transcription_timestamps
		MTP_long(randomId),
		MTPReplyMarkup(),
		sentEntities,
		MTPint(), // schedule_date
		MTPint(), // schedule_repeat_period
		MTPInputPeer(), // send_as
		MTPInputQuickReplyShortcut(), // quick_reply_shortcut
		MTPlong(), // effect
		MTP_long(options.starsApproved),
		Api::SuggestToMTP(options.suggest)
	)).done([=](
			const MTPUpdates &result,
			[[maybe_unused]] mtpRequestId requestId) {
		const auto apply = [=] { api->applyUpdates(result); };

		if constexpr (WithId<DoneCallback>) {
			done(apply, requestId);
		} else if constexpr (WithoutId<DoneCallback>) {
			done(apply);
		} else if constexpr (WithoutCallback<DoneCallback>) {
			done();
			apply();
		} else {
			t_bad_callback(done);
		}

		if (updateRecentStickers) {
			api->requestSpecialStickersForce(false, false, true);
		}
	}).fail([=](const MTP::Error &error, mtpRequestId requestId) {
		if constexpr (ErrorWithId<FailCallback>) {
			fail(error.type(), requestId);
		} else if constexpr (ErrorWithoutId<FailCallback>) {
			fail(error.type());
		} else if constexpr (WithoutCallback<FailCallback>) {
			fail();
		} else {
			t_bad_callback(fail);
		}
	}).send();
}

template <typename DoneCallback, typename FailCallback>
mtpRequestId SuggestMessageOrMedia(
		not_null<HistoryItem*> item,
		const TextWithEntities &textWithEntities,
		Data::WebPageDraft webpage,
		SendOptions options,
		DoneCallback &&done,
		FailCallback &&fail,
		std::optional<MTPInputMedia> inputMedia) {
	const auto wasMedia = item->media();
	if (!inputMedia && wasMedia && wasMedia->allowsEditCaption()) {
		if (const auto photo = wasMedia->photo()) {
			inputMedia = MTP_inputMediaPhoto(
				MTP_flags(0),
				photo->mtpInput(),
				MTPint(), // ttl_seconds
				MTPInputDocument()); // video
		} else if (const auto document = wasMedia->document()) {
			inputMedia = MTP_inputMediaDocument(
				MTP_flags(0),
				document->mtpInput(),
				MTPInputPhoto(), // video_cover
				MTPint(), // video_timestamp
				MTPint(), // ttl_seconds
				MTPstring()); // query
		}
	}
	if (inputMedia) {
		return SuggestMedia(
			item,
			textWithEntities,
			webpage,
			options,
			std::move(done),
			std::move(fail),
			inputMedia);
	}
	return SuggestMessage(
		item,
		textWithEntities,
		webpage,
		options,
		std::move(done),
		std::move(fail));
}

template <typename DoneCallback, typename FailCallback>
mtpRequestId EditMessage(
		not_null<HistoryItem*> item,
		const TextWithEntities &textWithEntities,
		Data::WebPageDraft webpage,
		SendOptions options,
		DoneCallback &&done,
		FailCallback &&fail,
		std::optional<MTPInputMedia> inputMedia = std::nullopt,
		bool editCaption = true) {
	if (item->computeSuggestionActions()
		== SuggestionActions::AcceptAndDecline) {
		return SuggestMessageOrMedia(
			item,
			textWithEntities,
			webpage,
			options,
			std::move(done),
			std::move(fail),
			inputMedia);
	}

	const auto session = &item->history()->session();
	const auto api = &session->api();

	const auto text = textWithEntities.text;
	const auto sentEntities = EntitiesToMTP(
		session,
		textWithEntities.entities,
		ConvertOption::SkipLocal);
	const auto media = item->media();

	const auto updateRecentStickers = inputMedia.has_value()
		? Api::HasAttachedStickers(*inputMedia)
		: false;

	const auto flags = ComputeEditMessageFlags(
		item,
		sentEntities,
		webpage,
		options,
		(editCaption && (!text.isEmpty() || media)),
		((media && inputMedia.has_value())
			|| (!webpage.removed && !webpage.url.isEmpty())),
		false);

	const auto id = EditMessageRequestId(item);
	return api->request(MTPmessages_EditMessage(
		MTP_flags(flags),
		item->history()->peer->input(),
		MTP_int(id),
		MTP_string(text),
		MTPVector<MTPTranscriptionTimestamp>(), // transcription_timestamps
		inputMedia.value_or(Data::WebPageForMTP(webpage, text.isEmpty())),
		MTPReplyMarkup(),
		sentEntities,
		MTP_int(options.scheduled),
		MTP_int(options.scheduleRepeatPeriod),
		MTP_int(item->shortcutId()),
		MTPInputRichMessage()
	)).done([=](
			const MTPUpdates &result,
			[[maybe_unused]] mtpRequestId requestId) {
		const auto apply = [=] { api->applyUpdates(result); };

		if constexpr (WithId<DoneCallback>) {
			done(apply, requestId);
		} else if constexpr (WithoutId<DoneCallback>) {
			done(apply);
		} else if constexpr (WithoutCallback<DoneCallback>) {
			done();
			apply();
		} else {
			t_bad_callback(done);
		}

		if (updateRecentStickers) {
			api->requestSpecialStickersForce(false, false, true);
		}
	}).fail([=](const MTP::Error &error, mtpRequestId requestId) {
		if constexpr (ErrorWithId<FailCallback>) {
			fail(error.type(), requestId);
		} else if constexpr (ErrorWithoutId<FailCallback>) {
			fail(error.type());
		} else if constexpr (WithoutCallback<FailCallback>) {
			fail();
		} else {
			t_bad_callback(fail);
		}
	}).send();
}

template <typename DoneCallback, typename FailCallback>
mtpRequestId EditMessage(
		not_null<HistoryItem*> item,
		SendOptions options,
		DoneCallback &&done,
		FailCallback &&fail,
		std::optional<MTPInputMedia> inputMedia = std::nullopt) {
	const auto &text = item->originalText();
	const auto webpage = (!item->media() || !item->media()->webpage())
		? Data::WebPageDraft{ .removed = true }
		: Data::WebPageDraft::FromItem(item);
	return EditMessage(
		item,
		text,
		webpage,
		options,
		std::forward<DoneCallback>(done),
		std::forward<FailCallback>(fail),
		inputMedia);
}

void EditMessageWithUploadedMedia(
		not_null<HistoryItem*> item,
		SendOptions options,
		MTPInputMedia media) {
	const auto session = &item->history()->session();
	const auto peer = item->history()->peer;
	const auto itemId = item->fullId();
	const auto done = [=](Fn<void()> applyUpdates) {
		if (const auto item = session->data().message(itemId)) {
			item->removeFromSharedMediaIndex();
			item->clearSavedMedia();
			item->addToSharedMediaIndex();
			item->setIsLocalUpdateMedia(true);
		}
		applyUpdates();
		if (const auto item = session->data().message(itemId)) {
			item->setIsLocalUpdateMedia(false);
		}
	};
	const auto fail = [=](const QString &error) {
		const auto notModified = (error == u"MESSAGE_NOT_MODIFIED"_q);
		const auto mediaInvalid = (error == u"MEDIA_NEW_INVALID"_q);
		if (notModified || mediaInvalid) {
			if (const auto item = session->data().message(itemId)) {
				item->returnSavedMedia();
			}
			session->data().sendHistoryChangeNotifications();
			if (mediaInvalid) {
				Ui::show(
					Ui::MakeInformBox(tr::lng_edit_media_invalid_file()),
					Ui::LayerOption::KeepOther);
			}
		} else {
			session->api().sendMessageFail(error, peer);
		}
	};

	EditMessage(item, options, done, fail, media);
}

} // namespace

MsgId EditMessageRequestId(not_null<HistoryItem*> item) {
	return item->isScheduled()
		? item->history()->session().scheduledMessages().lookupId(item)
		: item->isBusinessShortcut()
		? item->history()->session().data().shortcutMessages().lookupId(item)
		: item->id;
}

void RescheduleMessage(
		not_null<HistoryItem*> item,
		SendOptions options) {
	if (item->richPage()) {
		const auto session = &item->history()->session();
		const auto itemId = item->fullId();
		const auto edit = [=] {
			const auto item = session->data().message(itemId);
			if (!item || !item->isScheduled() || !item->richPage()) {
				return;
			}
			const auto serialize = [=]()
			-> std::optional<MTPInputRichMessage> {
				const auto fullPage = item->fullRichPage();
				const auto page = fullPage ? fullPage : item->richPage();
				if (!page) {
					return std::nullopt;
				}
				auto serialized = Iv::SerializeInputRichMessage(
					session,
					*page,
					Iv::SerializeInputRichMessageMode::FinalSubmit);
				using Status = Iv::SerializeInputRichMessageStatus;
				return (serialized.status == Status::Success)
					&& serialized.value
					? std::make_optional(std::move(*serialized.value))
					: std::nullopt;
			};
			EditRichMessage(item, serialize, options, nullptr, nullptr);
		};
		if (item->fullRichPage() || !item->richPage()->part) {
			edit();
		} else {
			Core::App().iv().resolveRichMessage(session, item, [=](
					std::shared_ptr<const Iv::RichPage> page) {
				if (page) {
					edit();
				}
			});
		}
		return;
	}
	const auto empty = [] {};
	options.invertCaption = item->invertMedia();
	EditMessage(item, options, empty, empty);
}

void EditMessageWithUploadedDocument(
		HistoryItem *item,
		RemoteFileInfo info,
		SendOptions options) {
	if (!item || !item->media() || !item->media()->document()) {
		return;
	}
	EditMessageWithUploadedMedia(
		item,
		options,
		PrepareUploadedDocument(item, std::move(info)));
}

void EditMessageWithUploadedPhoto(
		HistoryItem *item,
		RemoteFileInfo info,
		SendOptions options) {
	if (!item || !item->media() || !item->media()->photo()) {
		return;
	}
	EditMessageWithUploadedMedia(
		item,
		options,
		PrepareUploadedPhoto(item, std::move(info)));
}

mtpRequestId EditCaption(
		not_null<HistoryItem*> item,
		const TextWithEntities &caption,
		SendOptions options,
		Fn<void()> done,
		Fn<void(const QString &)> fail) {
	return EditMessage(
		item,
		caption,
		Data::WebPageDraft(),
		options,
		done,
		fail);
}

mtpRequestId EditAlbumMedia(
		not_null<HistoryItem*> item,
		const TextWithEntities *caption,
		SendOptions options,
		MTPInputMedia media,
		Fn<void()> done,
		Fn<void(const QString &)> fail) {
	const auto applyDone = [=](Fn<void()> apply) {
		apply();
		done();
	};
	return EditMessage(
		item,
		caption ? *caption : tr::marked(),
		{},
		options,
		applyDone,
		fail,
		std::move(media),
		caption != nullptr);
}

mtpRequestId EditTextMessage(
		not_null<HistoryItem*> item,
		const TextWithEntities &caption,
		Data::WebPageDraft webpage,
		SendOptions options,
		Fn<void(mtpRequestId requestId)> done,
		Fn<void(const QString &error, mtpRequestId requestId)> fail,
		MediaEdit edit) {
	const auto &[spoilered, videoCover, albumOrder, gif] = edit;
	if (albumOrder && albumOrder->changed()) {
		return ApplyAlbumOrder(
			item,
			caption,
			options,
			spoilered,
			videoCover,
			albumOrder,
			done,
			fail);
	}
	if (item->isWelcomeTemplate()) {
		const auto history = item->history();
		auto &welcome = history->session().welcomeMessages();
		welcome.edit(
			history,
			welcome.lookupId(item),
			caption,
			[=] {
				if (done) {
					done(0);
				}
			},
			[=](const QString &error) {
				if (fail) {
					fail(error, 0);
				}
			});
		return 0;
	}
	const auto media = item->media();
	const auto spoilerChanged = media
		&& HistoryView::MediaEditManager::CanBeSpoilered(item)
		&& (spoilered != media->hasSpoiler());
	const auto coverChanged = media
		&& media->document()
		&& (videoCover.photo
			? (videoCover.photo != media->videoCover())
			: (videoCover.cleared && media->videoCover() != nullptr));
	if (media && (gif || spoilerChanged || coverChanged)) {
		auto takeInputMedia = Fn<std::optional<MTPInputMedia>()>(nullptr);
		auto takeFileReference = Fn<QByteArray()>(nullptr);
		auto refreshCover = Fn<void(Fn<void(PhotoData*)>)>(nullptr);
		const auto ttlSeconds = media->ttlSeconds();
		if (gif) {
			takeInputMedia = [=] {
				return PrepareExistingDocument(gif, spoilered);
			};
			takeFileReference = [=] { return gif->fileReference(); };
		} else if (const auto photo = media->photo()) {
			using Flag = MTPDinputMediaPhoto::Flag;
			const auto flags = Flag()
				| (ttlSeconds ? Flag::f_ttl_seconds : Flag())
				| (spoilered ? Flag::f_spoiler : Flag());
			takeInputMedia = [=] {
				return MTP_inputMediaPhoto(
					MTP_flags(flags),
					photo->mtpInput(),
					MTP_int(ttlSeconds),
					MTPInputDocument()); // video
			};
			takeFileReference = [=] { return photo->fileReference(); };
		} else if (const auto document = media->document()) {
			using Flag = MTPDinputMediaDocument::Flag;
			const auto cover = std::make_shared<PhotoData*>(videoCover.photo
				? videoCover.photo
				: videoCover.cleared
				? nullptr
				: media->videoCover());
			const auto videoTimestamp = media->videoTimestamp();
			const auto flags = Flag()
				| (ttlSeconds ? Flag::f_ttl_seconds : Flag())
				| (spoilered ? Flag::f_spoiler : Flag())
				| (videoTimestamp ? Flag::f_video_timestamp : Flag())
				| (*cover ? Flag::f_video_cover : Flag());
			takeInputMedia = [=] {
				return MTP_inputMediaDocument(
					MTP_flags(flags),
					document->mtpInput(),
					(*cover
						? (*cover)->mtpInput()
						: MTPInputPhoto()),
					MTP_int(videoTimestamp),
					MTP_int(ttlSeconds),
					MTPstring()); // query
			};
			takeFileReference = [=] {
				return document->fileReference()
					+ (*cover ? (*cover)->fileReference() : QByteArray());
			};
			if (videoCover.photo && videoCover.refresh) {
				const auto refresh = videoCover.refresh;
				refreshCover = [=](Fn<void(PhotoData*)> refreshed) {
					refresh([=](PhotoData *fresh) {
						if (fresh) {
							*cover = fresh;
						}
						refreshed(fresh);
					});
				};
			}
		}

		const auto coverRefreshed = std::make_shared<bool>(false);
		const auto origin = item->fullId();
		const auto session = &item->history()->session();
		const auto api = &session->api();
		const auto performRequest = [=](
				const auto &repeatRequest,
				mtpRequestId originalRequestId) -> mtpRequestId {
			const auto item = session->data().message(origin);
			if (!item) {
				if (fail) {
					fail(u"MESSAGE_ID_INVALID"_q, originalRequestId);
				}
				return originalRequestId;
			}
			const auto usedFileReference = takeFileReference
				? takeFileReference()
				: QByteArray();
			const auto handleReference = [=](
					const QString &error,
					mtpRequestId requestId) {
				const auto operationId = originalRequestId
					? originalRequestId
					: requestId;
				if (!error.startsWith(u"FILE_REFERENCE_"_q)) {
					fail(error, operationId);
					return;
				}
				const auto retryOrFail = [=] {
					if (takeFileReference
						&& (takeFileReference() != usedFileReference)) {
						repeatRequest(repeatRequest, operationId);
					} else {
						fail(error, operationId);
					}
				};
				const auto refreshOrigin = [=] {
					const auto source = gif
						? gif->stickerOrGifOrigin()
						: Data::FileOrigin(origin);
					api->refreshFileReference(source, [=](const auto &) {
						retryOrFail();
					});
				};
				if (refreshCover && !*coverRefreshed) {
					*coverRefreshed = true;
					refreshCover([=](PhotoData *fresh) {
						if (fresh) {
							retryOrFail();
						} else {
							refreshOrigin();
						}
					});
				} else {
					refreshOrigin();
				}
			};
			const auto callback = [=](
					Fn<void()> applyUpdates,
					mtpRequestId requestId) {
				applyUpdates();
				done(originalRequestId ? originalRequestId : requestId);
			};
			const auto requestId = EditMessage(
				item,
				caption,
				webpage,
				options,
				callback,
				handleReference,
				takeInputMedia ? takeInputMedia() : std::nullopt);
			return originalRequestId ? originalRequestId : requestId;
		};
		return performRequest(performRequest, 0);
	}

	const auto callback = [=](Fn<void()> applyUpdates, mtpRequestId id) {
		applyUpdates();
		done(id);
	};
	return EditMessage(
		item,
		caption,
		webpage,
		options,
		callback,
		fail,
		std::nullopt);
}

mtpRequestId EditRichMessage(
		not_null<HistoryItem*> item,
		Fn<std::optional<MTPInputRichMessage>()> richMessage,
		SendOptions options,
		Fn<void(mtpRequestId requestId)> done,
		Fn<void(const QString &error, mtpRequestId requestId)> fail) {
	if (item->isWelcomeTemplate()) {
		const auto history = item->history();
		auto &welcome = history->session().welcomeMessages();
		welcome.editRich(
			history,
			welcome.lookupId(item),
			std::move(richMessage),
			[=] {
				if (done) {
					done(0);
				}
			},
			[=](const QString &error) {
				if (fail) {
					fail(error, 0);
				}
			});
		return 0;
	}
	const auto session = &item->history()->session();
	const auto api = &session->api();
	const auto sentEntities = MTPVector<MTPMessageEntity>();
	const auto flags = ComputeEditMessageFlags(
		item,
		sentEntities,
		Data::WebPageDraft(),
		options,
		false,
		false,
		true);
	const auto id = EditMessageRequestId(item);
	const auto origin = item->fullId();
	const auto performRequest = [=](
			const auto &repeatRequest,
			mtpRequestId originalRequestId,
			bool refreshed) -> mtpRequestId {
		const auto item = session->data().message(origin);
		const auto current = (item && richMessage)
			? richMessage()
			: std::nullopt;
		const auto requestId = originalRequestId ? originalRequestId : 0;
		if (!current) {
			if (fail) {
				fail(QString(), requestId);
			}
			return requestId;
		}
		return api->request(MTPmessages_EditMessage(
			MTP_flags(flags),
			item->history()->peer->input(),
			MTP_int(id),
			MTPstring(),
			MTPVector<MTPTranscriptionTimestamp>(), // transcription_timestamps
			MTPInputMedia(),
			MTPReplyMarkup(),
			sentEntities,
			MTP_int(options.scheduled),
			MTP_int(options.scheduleRepeatPeriod),
			MTP_int(item->shortcutId()),
			*current
		)).done([=](const MTPUpdates &result, mtpRequestId requestId) {
			api->applyUpdates(result);
			if (done) {
				done(originalRequestId ? originalRequestId : requestId);
			}
		}).fail([=](const MTP::Error &error, mtpRequestId requestId) {
			if (!refreshed && error.type().startsWith(u"FILE_REFERENCE_"_q)) {
				api->refreshFileReference(origin, [=](const auto &) {
					repeatRequest(
						repeatRequest,
						originalRequestId ? originalRequestId : requestId,
						true);
				});
			} else if (fail) {
				fail(error.type(), originalRequestId ? originalRequestId : requestId);
			}
		}).send();
	};
	return performRequest(performRequest, 0, false);
}

void EditTodoList(
		not_null<HistoryItem*> item,
		const TodoListData &data,
		SendOptions options,
		Fn<void(mtpRequestId requestId)> done,
		Fn<void(const QString &error, mtpRequestId requestId)> fail) {
	const auto callback = [=](Fn<void()> applyUpdates, mtpRequestId id) {
		applyUpdates();
		done(id);
	};
	EditMessage(
		item,
		options,
		callback,
		fail,
		MTP_inputMediaTodo(TodoListDataToMTP(&data)));
}

} // namespace Api
