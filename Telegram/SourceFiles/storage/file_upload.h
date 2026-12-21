/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "api/api_common.h"
#include "base/timer.h"
#include "base/weak_ptr.h"
#include "mtproto/facade.h"

class ApiWrap;
struct FilePrepareResult;

namespace Api {
enum class SendProgressType;
} // namespace Api

namespace Main {
class Session;
} // namespace Main

namespace Storage {

// MTP big files methods used for files greater than 30mb.
constexpr auto kUseBigFilesFrom = 30 * 1024 * 1024;

struct UploadedMedia {
	uint64 id = 0;
	FullMsgId fullId;
	Api::RemoteFileInfo info;
	Api::SendOptions options;
	bool edit = false;
};

struct UploadSecureProgress {
	FullMsgId fullId;
	int64 offset = 0;
	int64 size = 0;
};

struct UploadFileProgress {
	FullMsgId fullId;
	int64 offset = 0;
	int64 size = 0;
};

struct UploadSecureDone {
	FullMsgId fullId;
	uint64 fileId = 0;
	int partsCount = 0;
};

class Uploader final : public base::has_weak_ptr {
public:
	explicit Uploader(not_null<ApiWrap*> api);
	~Uploader();

	[[nodiscard]] Main::Session &session() const;
	[[nodiscard]] FullMsgId currentUploadId() const;

	void upload(
		FullMsgId itemId,
		const std::shared_ptr<FilePrepareResult> &file);

	void pause(FullMsgId itemId);
	void unpause(FullMsgId itemId);
	[[nodiscard]] bool isPaused(FullMsgId itemId) const;
	void cancel(FullMsgId itemId);
	void cancelAll();

	[[nodiscard]] rpl::producer<UploadedMedia> photoReady() const {
		return _photoReady.events();
	}
	[[nodiscard]] rpl::producer<UploadedMedia> documentReady() const {
		return _documentReady.events();
	}
	[[nodiscard]] rpl::producer<UploadedMedia> secondaryFileReady() const {
		return _secondaryFileReady.events();
	}
	[[nodiscard]] rpl::producer<UploadSecureDone> secureReady() const {
		return _secureReady.events();
	}
	[[nodiscard]] rpl::producer<FullMsgId> photoProgress() const {
		return _photoProgress.events();
	}
	[[nodiscard]] rpl::producer<FullMsgId> documentProgress() const {
		return _documentProgress.events();
	}
	[[nodiscard]] auto secureProgress() const
	-> rpl::producer<UploadSecureProgress> {
		return _secureProgress.events();
	}
	[[nodiscard]] auto secondaryFileProgress() const
	-> rpl::producer<UploadFileProgress> {
		return _secondaryFileProgress.events();
	}
	[[nodiscard]] rpl::producer<FullMsgId> photoFailed() const {
		return _photoFailed.events();
	}
	[[nodiscard]] rpl::producer<FullMsgId> documentFailed() const {
		return _documentFailed.events();
	}
	[[nodiscard]] rpl::producer<FullMsgId> secondaryFileFailed() const {
		return _secondaryFileFailed.events();
	}
	[[nodiscard]] rpl::producer<FullMsgId> secureFailed() const {
		return _secureFailed.events();
	}

	[[nodiscard]] rpl::producer<FullMsgId> nonPremiumDelays() const {
		return _nonPremiumDelays.events();
	}

	void unpause();
	void stopSessions();

private:
	struct Entry;
	struct Request;

	enum class SendResult : uchar {
		Success,
		Failed,
		DcIndexFull,
	};

	struct PrepareQueue {
		std::deque<FullMsgId> list;
		bool running = false;
	};

	void maybeSend();
	void startTranscode(FullMsgId itemId);
	void maybeStartTranscode();
	void maybeStartTranscode(PrepareQueue &queue);
	void runTranscode(FullMsgId itemId);
	void updatePrepareProgress(FullMsgId itemId, float64 progress);
	void finishTranscode(
		FullMsgId itemId,
		QByteArray bytes,
		const QString &path);
	[[nodiscard]] bool canAddDcIndex() const;
	[[nodiscard]] std::optional<uchar> chooseDcIndexForNextRequest(
		const base::flat_set<uchar> &used);
	[[nodiscard]] Entry *chooseEntryForNextRequest();
	[[nodiscard]] SendResult sendPart(not_null<Entry*> entry, uchar dcIndex);
	[[nodiscard]] auto sendDocPart(not_null<Entry*> entry, uchar dcIndex)
		-> SendResult;
	[[nodiscard]] auto sendSlicedPart(not_null<Entry*> entry, uchar dcIndex)
		-> SendResult;
	[[nodiscard]] QByteArray readDocPart(not_null<Entry*> entry);
	void readSecretPart(not_null<Entry*> entry);
	void removeDcIndex();
	void retireDcIndex(int dcIndex);

	template <typename Prepared>
	void sendPreparedRequest(Prepared &&prepared, Request &&request);

	void maybeFinishFront();
	void finishFront();

	void classifyRequest(const Request &request);
	void partLoaded(const MTPBool &result, mtpRequestId requestId);
	void partFailed(const MTP::Error &error, mtpRequestId requestId);
	Request finishRequest(mtpRequestId requestId);

	void uploadVideoCover(
		UploadedMedia &&video,
		std::shared_ptr<FilePrepareResult> videoCover);
	void uploadCoverAsPhoto(FullMsgId videoId, UploadedMedia &&cover);

	void processPhotoProgress(FullMsgId itemId);
	void processPhotoFailed(FullMsgId itemId);
	void processDocumentProgress(FullMsgId itemId);
	void processDocumentFailed(FullMsgId itemId);

	void notifyFailed(const Entry &entry);
	void failed(FullMsgId itemId);
	void cancelRequests(FullMsgId itemId);
	void cancelAllRequests();
	void clear();

	void sendProgressUpdate(
		not_null<HistoryItem*> item,
		Api::SendProgressType type,
		int progress = 0);

	const not_null<ApiWrap*> _api;

	std::vector<Entry> _queue;
	PrepareQueue _transcodeQueue;
	PrepareQueue _archiveQueue;

	base::flat_map<mtpRequestId, Request> _requests;
	std::vector<int> _sentPerDcIndex;
	int _activeDcIndicesCount = 0;

	// Fast requests since the latest dc index addition.
	base::flat_set<uchar> _dcIndicesWithFastRequests;
	crl::time _latestDcIndexAdded = 0;
	crl::time _latestDcIndexRemoved = 0;

	base::flat_map<FullMsgId, FullMsgId> _videoIdToCoverId;
	base::flat_map<FullMsgId, UploadedMedia> _videoWaitingCover;

	FullMsgId _pausedId;
	base::flat_set<FullMsgId> _pausedItems;
	base::Timer _nextTimer, _stopSessionsTimer;

	rpl::event_stream<UploadedMedia> _photoReady;
	rpl::event_stream<UploadedMedia> _documentReady;
	rpl::event_stream<UploadedMedia> _secondaryFileReady;
	rpl::event_stream<UploadSecureDone> _secureReady;
	rpl::event_stream<FullMsgId> _photoProgress;
	rpl::event_stream<FullMsgId> _documentProgress;
	rpl::event_stream<UploadFileProgress> _secondaryFileProgress;
	rpl::event_stream<UploadSecureProgress> _secureProgress;
	rpl::event_stream<FullMsgId> _photoFailed;
	rpl::event_stream<FullMsgId> _documentFailed;
	rpl::event_stream<FullMsgId> _secondaryFileFailed;
	rpl::event_stream<FullMsgId> _secureFailed;
	rpl::event_stream<FullMsgId> _nonPremiumDelays;

	rpl::lifetime _lifetime;

};

} // namespace Storage
