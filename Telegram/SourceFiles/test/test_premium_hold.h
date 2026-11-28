/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/basic_types.h"

#include <optional>

class UserData;

namespace Main {
class Session;
} // namespace Main

namespace Test {

class Runner;

// A hold that keeps the Premium flag of one session's own user at a value
// the scenario chooses while server copies of that user keep arriving.
// Each change it makes is one local flag change, published as a server
// change is; nothing is sent to the server. Reference:
// docs/helpers/test_premium_hold.md.
//
// Main thread only. One process has one hold, bound to one session at a
// time; its callers run serially, and there is no nesting. A Release build
// without the harness defines IncomingUserPremium() alone.

// Called by Data::Session::processUser() for the Premium bit of every
// incoming user, not by scenarios. Returns |served|, except for the held
// live session's own |user|: then the reading records |served| and the
// held bit is returned.
[[nodiscard]] bool IncomingUserPremium(not_null<UserData*> user, bool served);

// |held| is the held bit, empty when nothing is held; an engaged false is
// a hold. |served| is the bit the server last served for the held
// session's own user: that session's premium() at a fresh hold, then each
// incoming copy's bit. |restoring| counts the incoming copies during the
// hold whose bit differed from the held one and was kept from applying.
// After a release the reading keeps |served| and |restoring| with |held|
// empty, until the next fresh hold.
struct SelfPremiumHoldReading {
	std::optional<bool> held;
	bool served = false;
	int restoring = 0;
};

// Holds |session|'s own user at |premium|. A fresh hold - nothing held, or
// a hold bound to another or a destroyed session - binds |session| weakly,
// takes its premium() as |served| and resets |restoring|; once per process
// it also registers ReleaseSelfPremium() with runner->onFinish, so every
// finish path releases. Calling it again on the held session keeps
// |served| and |restoring| and only sets the held bit. The hold is in
// force before the flag changes, and the change reaches subscribers once
// when the bit differs, not at all when that bit is already in force.
// Release before holding on another session: a fresh hold there leaves
// the first session's user at its held bit until that user's next server
// copy.
void HoldSelfPremium(
	not_null<Runner*> runner,
	not_null<Main::Session*> session,
	bool premium);

// Clears the hold and its binding first, so the next server copy applies
// again, then sets the bound session's own user to the last served bit
// when that session still lives: one change when it differs from the held
// bit. A destroyed session needs nothing written. Without a hold it
// changes nothing, so the finish callback after an explicit release only
// writes the release-skipped row.
void ReleaseSelfPremium();

[[nodiscard]] SelfPremiumHoldReading ReadSelfPremiumHold();

// The hold's self-test on the primary window's active Test session: it
// holds the opposite of the served value for at least 60 s while opening
// two chats in the background, releases it, then restores the chat and
// window state it found. A fixture refusal is a "fixture gate:" FAIL, after
// which only that restoration runs. Steps and how to run it: the
// reference, "Verification".
void AppendSelfPremiumHoldSelfTest(not_null<Runner*> runner);

} // namespace Test
