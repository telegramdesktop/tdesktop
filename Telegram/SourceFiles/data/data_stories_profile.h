/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Data {

class StoryProfileChanges final {
public:
	void stage(uint64 sequence, bool inProfile);
	[[nodiscard]] bool startRequest(uint64 sequence);
	[[nodiscard]] bool finish(uint64 sequence, bool accepted);

	[[nodiscard]] bool current() const;
	[[nodiscard]] int countDelta() const;
	[[nodiscard]] bool empty() const;

private:
	base::flat_map<uint64, bool> _edits;
	uint64 _sent = 0;
	bool _confirmed = false;

};

} // namespace Data
