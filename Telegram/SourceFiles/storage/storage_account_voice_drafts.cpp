/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/storage_account_voice_drafts.h"

#include "base/unixtime.h"
#include "main/main_account.h"
#include "main/main_session.h"
#include "storage/details/storage_file_utilities.h"

#include <crl/crl_semaphore.h>
#include <QtCore/QDir>
#include <QtCore/QSaveFile>

namespace Storage {
namespace {

constexpr auto kVersion = quint32(2);

[[nodiscard]] QString AudioPath(const QString &path, FileKey file) {
	return path + details::ToFilePart(file) + 's';
}

[[nodiscard]] bool WriteAudio(
		const QString &path,
		const MTP::AuthKeyPtr &key,
		VoiceDraftId id,
		const VoiceDraft &draft) {
	auto data = details::EncryptedDescriptor(draft.bytes.size());
	data.stream
		<< SerializePeerId(id.peer)
		<< id.key.serialize()
		<< qint64(draft.duration)
		<< draft.waveform
		<< draft.bytes;
	const auto bytes = details::PrepareEncrypted(data, key);
	auto file = QSaveFile(AudioPath(path, draft.file));
	return QDir().mkpath(path)
		&& file.open(QIODevice::WriteOnly)
		&& (file.write(bytes) == bytes.size())
		&& file.commit();
}

[[nodiscard]] std::optional<VoiceDraft> ReadAudio(
		const QString &path,
		const MTP::AuthKeyPtr &key,
		VoiceDraftId id,
		FileKey file) {
	auto source = QFile(AudioPath(path, file));
	if (!source.open(QIODevice::ReadOnly)) {
		if (source.exists()) {
			return std::nullopt;
		}
		return VoiceDraft();
	}
	const auto bytes = source.readAll();
	if (source.error() != QFileDevice::NoError) {
		return std::nullopt;
	}
	auto data = details::EncryptedDescriptor();
	if (!details::DecryptLocal(data, bytes, key)) {
		return VoiceDraft();
	}
	auto draft = VoiceDraft();
	auto peer = quint64();
	auto serialized = qint64();
	auto duration = qint64();
	data.stream
		>> peer
		>> serialized
		>> duration
		>> draft.waveform
		>> draft.bytes;
	if (!details::CheckStreamStatus(data.stream)
		|| peer != SerializePeerId(id.peer)
		|| serialized != id.key.serialize()
		|| duration <= 0
		|| draft.bytes.isEmpty()) {
		return VoiceDraft();
	}
	draft.duration = duration;
	draft.file = file;
	return draft;
}

} // namespace

struct VoiceDrafts::Pending {
	VoiceDraftId id;
	VoiceDraft draft;
	Fn<void(bool)> done;
	std::vector<Fn<void(VoiceDraft)>> readers;
	TimeId date = 0;
	bool detached = false;
	crl::semaphore ready;
	bool success = false;
};

VoiceDrafts &Account::voiceDrafts() {
	if (!_voiceDrafts) {
		_voiceDrafts = std::make_unique<VoiceDrafts>(
			VoiceDrafts::Path(_basePath),
			_localKey,
			_owner->session().userId());
	}
	return *_voiceDrafts;
}

QString VoiceDrafts::Path(const QString &basePath) {
	return basePath + u"voice/"_q;
}

VoiceDrafts::VoiceDrafts(QString path, MTP::AuthKeyPtr key, UserId user)
: _path(std::move(path))
, _key(std::move(key))
, _user(user) {
	readIndex();
}

VoiceDrafts::~VoiceDrafts() {
	if (_writing) {
		_writing->readers.clear();
		_writing->done = nullptr;
		finishWrite();
	}
}

void VoiceDrafts::readIndex() {
	auto data = details::FileReadDescriptor();
	if (!details::ReadEncryptedFile(data, u"index"_q, _path, _key)) {
		return;
	}
	auto version = quint32();
	auto user = quint64();
	auto count = quint32();
	data.stream >> version >> user >> count;
	if (!version || version > kVersion || user != _user.bare) {
		return;
	}
	auto entries = base::flat_map<VoiceDraftId, Entry>();
	for (auto i = quint32(); i != count; ++i) {
		auto peer = quint64();
		auto key = qint64();
		auto entry = Entry();
		auto &options = entry.options;
		data.stream
			>> peer
			>> key
			>> entry.file
			>> entry.date
			>> options.left
			>> options.right
			>> options.once;
		if (version >= 2) {
			auto edited = false;
			data.stream >> options.liveText >> edited;
			if (edited) {
				data.stream >> options.editedText.emplace();
			}
		}
		if (!details::CheckStreamStatus(data.stream)) {
			return;
		}
		const auto id = VoiceDraftId{
			DeserializePeerId(peer),
			Data::DraftKey::FromSerialized(key),
		};
		if (id.peer
			&& id.key.isLocal()
			&& entry.file
			&& entry.date
			&& options.left >= 0.
			&& options.left < options.right
			&& options.right <= 1.) {
			entries.emplace(id, entry);
		}
	}
	_entries = std::move(entries);
}

bool VoiceDrafts::writeIndex() const {
	auto data = details::EncryptedDescriptor(0);
	data.stream
		<< kVersion
		<< quint64(_user.bare)
		<< quint32(_entries.size());
	for (const auto &[id, entry] : _entries) {
		data.stream
			<< SerializePeerId(id.peer)
			<< id.key.serialize()
			<< entry.file
			<< entry.date
			<< entry.options.left
			<< entry.options.right
			<< entry.options.once
			<< entry.options.liveText
			<< entry.options.editedText.has_value();
		if (entry.options.editedText) {
			data.stream << *entry.options.editedText;
		}
	}
	auto file = details::FileWriteDescriptor(u"index"_q, _path, true);
	file.writeEncrypted(data, _key);
	return file.finish();
}

TimeId VoiceDrafts::date(VoiceDraftId id) const {
	if (const auto i = _unsaved.find(id); i != end(_unsaved)) {
		return i->second->date;
	}
	const auto i = _entries.find(id);
	return (i != end(_entries)) ? i->second.date : 0;
}

FileKey VoiceDrafts::file(VoiceDraftId id) const {
	if (_writing && _writing->id == id) {
		return _writing->draft.file;
	}
	if (const auto i = _unsaved.find(id); i != end(_unsaved)) {
		return i->second->draft.file;
	}
	const auto i = _entries.find(id);
	return (i != end(_entries)) ? i->second.file : 0;
}

void VoiceDrafts::read(VoiceDraftId id, Fn<void(VoiceDraft)> done) {
	const auto current = file(id);
	if (!current) {
		done({});
		return;
	} else if (_writing && _writing->id == id) {
		_writing->readers.push_back(std::move(done));
		return;
	} else if (const auto i = _unsaved.find(id); i != end(_unsaved)) {
		done(i->second->draft);
		return;
	}
	const auto path = _path;
	const auto key = _key;
	const auto weak = base::make_weak(this);
	crl::async([=] {
		auto draft = ReadAudio(path, key, id, current);
		crl::on_main(weak, [=, draft = std::move(draft)]() mutable {
			if (file(id) != current) {
				read(id, std::move(done));
				return;
			} else if (!draft) {
				done({});
				return;
			}
			if (draft->file) {
				draft->options = _entries.find(id)->second.options;
			} else {
				clear(id);
			}
			done(std::move(*draft));
		});
	});
}

FileKey VoiceDrafts::write(
		VoiceDraftId id,
		const VoiceDraft &draft,
		Fn<void(bool)> done,
		Fn<void(VoiceDraft&)> capture) {
	Expects(id.peer && id.key.isLocal());
	Expects(capture || (!draft.bytes.isEmpty() && draft.duration > 0));

	if (_writing) {
		finishWrite();
	}
	if (file(id) != draft.file) {
		return 0;
	}
	const auto job = std::make_shared<Pending>();
	_writing = job;
	job->id = id;
	job->draft = draft;
	job->draft.file = details::GenerateKey(_path);
	job->done = std::move(done);
	job->detached = bool(capture);
	const auto path = _path;
	const auto key = _key;
	const auto weak = base::make_weak(this);
	crl::async([=] {
		if (capture) {
			capture(job->draft);
		}
		job->success = !job->draft.bytes.isEmpty()
			&& WriteAudio(path, key, id, job->draft);
		job->ready.release();
		crl::on_main(weak, [=] {
			if (_writing == job) {
				finishWrite();
			}
		});
	});
	return job->draft.file;
}

void VoiceDrafts::finishWrite() {
	const auto job = base::take(_writing);
	job->ready.acquire();
	const auto id = job->id;
	const auto file = job->draft.file;
	auto success = job->success;
	if (success) {
		auto &entry = _entries[id];
		const auto previous = entry;
		entry = { file, base::unixtime::now(), job->draft.options };
		success = writeIndex();
		if (success) {
			if (previous.file) {
				details::ClearKey(previous.file, _path);
			}
		} else if (previous.file) {
			entry = previous;
		} else {
			_entries.remove(id);
		}
	}
	if (!success) {
		details::ClearKey(file, _path);
	}
	if (const auto done = base::take(job->done)) {
		const auto empty = job->draft.bytes.isEmpty();
		if (success) {
			_unsaved.remove(id);
		} else if (job->detached && !empty) {
			job->date = base::unixtime::now();
			_unsaved[id] = job;
		}
		if (success || (job->detached && !empty)) {
			_changes.fire_copy(id);
		}
		done(success || empty);
		for (auto &reader : base::take(job->readers)) {
			if (this->file(id) == file) {
				reader(job->draft);
			} else {
				read(id, std::move(reader));
			}
		}
	} else {
		for (const auto &reader : job->readers) {
			reader({});
		}
	}
}

bool VoiceDrafts::flush() {
	if (_writing) {
		finishWrite();
	}
	while (!_unsaved.empty()) {
		const auto job = _unsaved.begin()->second;
		if (!write(job->id, job->draft, [](bool) {})) {
			return false;
		}
		finishWrite();
		if (_unsaved.contains(job->id)) {
			return false;
		}
	}
	return true;
}

bool VoiceDrafts::update(
		VoiceDraftId id,
		FileKey file,
		VoiceDraftOptions options) {
	if (_writing && _writing->id == id) {
		if (_writing->draft.file != file) {
			return false;
		}
		_writing->draft.options = options;
		return true;
	} else if (const auto i = _unsaved.find(id); i != end(_unsaved)) {
		if (i->second->draft.file != file) {
			return false;
		}
		i->second->draft.options = options;
		_changes.fire_copy(id);
		return true;
	}
	const auto i = _entries.find(id);
	if (i == end(_entries) || i->second.file != file) {
		return false;
	}
	auto &current = i->second.options;
	if (current == options) {
		return true;
	}
	const auto previous = current;
	current = options;
	if (!writeIndex()) {
		current = previous;
		return false;
	}
	_changes.fire_copy(id);
	return true;
}

void VoiceDrafts::clear(VoiceDraftId id) {
	_cleared.fire_copy(id);
	if (_writing && _writing->id == id) {
		_writing->done = nullptr;
		finishWrite();
	}
	const auto removed = _unsaved.remove(id);
	const auto i = _entries.find(id);
	if (i == end(_entries)) {
		if (removed) {
			_changes.fire_copy(id);
		}
		return;
	}
	details::ClearKey(i->second.file, _path);
	_entries.erase(i);
	if (!writeIndex()) {
		LOG(("Storage Error: Could not clear voice draft index entries."));
	}
	_changes.fire_copy(id);
}

void VoiceDrafts::clearPeer(PeerId peer) {
	_cleared.fire({ peer });
	if (_writing && _writing->id.peer == peer) {
		_writing->done = nullptr;
		finishWrite();
	}
	auto ids = std::vector<VoiceDraftId>();
	for (const auto &[id, entry] : _entries) {
		if (id.peer == peer) {
			ids.push_back(id);
		}
	}
	for (const auto &[id, job] : _unsaved) {
		if (id.peer == peer && !_entries.contains(id)) {
			ids.push_back(id);
		}
	}
	if (ids.empty()) {
		return;
	}
	for (const auto &id : ids) {
		_unsaved.remove(id);
		if (const auto i = _entries.find(id); i != end(_entries)) {
			details::ClearKey(i->second.file, _path);
			_entries.erase(i);
		}
	}
	if (!writeIndex()) {
		LOG(("Storage Error: Could not clear voice draft index entries."));
	}
	for (const auto &id : ids) {
		_changes.fire_copy(id);
	}
}

rpl::producer<VoiceDraftId> VoiceDrafts::cleared() const {
	return _cleared.events();
}

rpl::producer<VoiceDraftId> VoiceDrafts::changes() const {
	return _changes.events();
}

} // namespace Storage
