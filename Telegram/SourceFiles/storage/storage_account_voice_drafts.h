/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/weak_ptr.h"
#include "storage/storage_account.h"

namespace Storage {

struct VoiceDraftId {
	PeerId peer = 0;
	Data::DraftKey key = Data::DraftKey::None();

	friend auto operator<=>(VoiceDraftId, VoiceDraftId) = default;
};

struct VoiceDraftOptions {
	float64 left = 0.;
	float64 right = 1.;
	bool once = false;
	bool liveText = false;
	std::optional<QString> editedText;

	friend bool operator==(VoiceDraftOptions, VoiceDraftOptions) = default;
};

struct VoiceDraft {
	QByteArray bytes;
	VoiceWaveform waveform;
	crl::time duration = 0;
	VoiceDraftOptions options;
	FileKey file = 0;
};

class VoiceDrafts final : public base::has_weak_ptr {
public:
	VoiceDrafts(QString path, MTP::AuthKeyPtr key, UserId user);
	~VoiceDrafts();

	[[nodiscard]] static QString Path(const QString &basePath);
	[[nodiscard]] TimeId date(VoiceDraftId id) const;
	[[nodiscard]] FileKey file(VoiceDraftId id) const;
	void read(VoiceDraftId id, Fn<void(VoiceDraft)> done);
	[[nodiscard]] FileKey write(
		VoiceDraftId id,
		const VoiceDraft &draft,
		Fn<void(bool)> done,
		Fn<void(VoiceDraft&)> capture = nullptr);
	[[nodiscard]] bool flush();
	[[nodiscard]] bool update(
		VoiceDraftId id,
		FileKey file,
		VoiceDraftOptions options);
	void clear(VoiceDraftId id);
	void clearPeer(PeerId peer);

	[[nodiscard]] rpl::producer<VoiceDraftId> changes() const;
	[[nodiscard]] rpl::producer<VoiceDraftId> cleared() const;

private:
	struct Entry {
		FileKey file = 0;
		TimeId date = 0;
		VoiceDraftOptions options;
	};

	struct Pending;

	void finishWrite();
	void readIndex();
	[[nodiscard]] bool writeIndex() const;

	const QString _path;
	const MTP::AuthKeyPtr _key;
	const UserId _user;
	base::flat_map<VoiceDraftId, Entry> _entries;
	std::shared_ptr<Pending> _writing;
	base::flat_map<VoiceDraftId, std::shared_ptr<Pending>> _unsaved;
	rpl::event_stream<VoiceDraftId> _changes;
	rpl::event_stream<VoiceDraftId> _cleared;

};

} // namespace Storage
