/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "storage/storage_account_voice_drafts.h"

namespace Ui {
struct RoundVideoResult;
} // namespace Ui

namespace HistoryView::Controls {

class VoiceLiveText;

class VoiceDraft final : public base::has_weak_ptr {
public:
	VoiceDraft(
		not_null<Main::Session*> session,
		Storage::VoiceDraftId id,
		Fn<void()> changed);

	void read(Fn<void(Storage::VoiceDraft)> done);
	[[nodiscard]] bool matches(PeerId peer, Data::DraftKey key) const;
	[[nodiscard]] bool saving() const;
	[[nodiscard]] bool cleared() const;
	void watchEdits(not_null<VoiceLiveText*> liveText, Fn<void()> save);
	[[nodiscard]] bool editsPending() const;
	[[nodiscard]] bool save(
		const Ui::RoundVideoResult &data,
		Storage::VoiceDraftOptions options,
		const VoiceLiveText *liveText,
		bool audioChanged,
		Fn<void(bool)> done);
	[[nodiscard]] bool canDetach() const;
	void detach(
		bool once,
		const VoiceLiveText *liveText,
		Fn<void(Storage::VoiceDraft&)> capture,
		Fn<void(bool)> done);
	[[nodiscard]] Fn<void()> clearCallback() const;

private:
	void saveText(
		Storage::VoiceDraftOptions &options,
		const VoiceLiveText *liveText);

	const not_null<Main::Session*> _session;
	const Storage::VoiceDraftId _id;
	Storage::FileKey _file = 0;
	base::Timer _saveEdits;
	bool _hadLiveText = false;
	std::optional<QString> _editedText;
	bool _audioChanged = false;
	bool _saving = false;
	bool _cleared = false;
	rpl::lifetime _lifetime;

};

} // namespace HistoryView::Controls
