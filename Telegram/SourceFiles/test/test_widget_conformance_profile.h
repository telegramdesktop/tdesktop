/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/basic_types.h"

#include <QtCore/QJsonObject>
#include <QtCore/QJsonValue>
#include <QtCore/QSet>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <memory>

// The widget conformance runner's profile cases: a manifest entry with
// `"surface": "profile"` run as the bot's profile page widget on the real
// Info profile screen (Info::Profile::BotWidgetPage) of the launch's chat,
// a Test bot, instead of as a message of that chat. The run opens the
// bot's profile, waits for the synchronous application of a full-user
// reply of the bot after the open's admission boundary, sets the case
// locally with
// UserData::setBotProfileWidget(), the setter the server's
// updateBotProfileWidget handler calls, and lets the page rebuild itself;
// its result, log, death and barrier are the runner's shared stages, read
// through the page's runtime. Taps are real Qt input through
// test_qpa_mouse.h on the page's body. Internal to the runner's
// translation units; reference:
// docs/helpers/test_widget_conformance_profile.md.

namespace Tgw {
class Runtime;
} // namespace Tgw

namespace Test {
class Runner;
struct WidgetConformanceArgs;
struct WidgetOpsSelfCheckRow;
} // namespace Test

namespace Test::Conformance {

struct ConformanceRun;
struct ConformanceState;
struct ManifestTest;
struct OmittedRun;

// ---------------------------------------------------------------------
// Selection and the run record, for test_widget_conformance.cpp.

// For a run of a profile entry, at selection: its key
// "<id>|<theme>|profile" (no width, the page's is its own) in the run and
// its fixture record, its empty page record (ConformanceRun::profile) and
// every manifest stage refused page-crop-unsupported. Nothing for a chat
// entry's run.
void PrepareProfileRun(const ManifestTest &test, ConformanceRun &run);

// Why the selection leaves a well-formed |test| to another launch
// (`elsewhere`), or empty: a profile entry |args| does not name in its
// ids, else the chat its kind needs that |args|'s chat is not, by its id
// (ChatPartition()).
[[nodiscard]] QString ElsewhereReason(
	const ManifestTest &test,
	const WidgetConformanceArgs &args);

// The run file note's text for the run widths: "each at <width> CSS px",
// or with profile runs selected each chat run at it and each profile run
// at its page's own width.
[[nodiscard]] QString RunWidthsText(
	const ConformanceState &state,
	int width);

// |entry|, an omittedRuns entry of |omitted|, with a null width and
// `surface` "profile" for a profile entry's omission; unchanged otherwise.
[[nodiscard]] QJsonObject ProfileOmittedEntry(
	const ConformanceState &state,
	const OmittedRun &omitted,
	QJsonObject entry);

// What the totals' focus Check adds for the completed profile runs, which
// have no compose field and are not judged: empty when there are none.
[[nodiscard]] QString ProfileFocusNote(const ConformanceState &state);

// The run file extras of a profile run, completed or not, from
// InsertContextExtras(): `surface` "profile", `width` the page core's CSS
// width once measured (0 for a completed run without one, else null), no
// chat load-view comparison in `view` (no `loadView`, no `viewChanged`:
// `page.case` and `page.snapshot` name the admitted and current page), and
// `page`, every observation made so far (the open with its admission
// boundary, the case and its page, the snapshot, a replacement and the
// cleanup). Nothing for a chat run.
void InsertProfileExtra(QJsonObject &entry, const ConformanceRun &run);

// The run file's notes on the profile cases, from ContextNotes(), when the
// launch selected or left out any; none otherwise. Their inset note gives
// a profile run's rule: measured chrome insets are permitted, never
// safe-area-not-zero, and a loaded run without a reading is still refused
// safe-area-unmeasured.
[[nodiscard]] QStringList ProfileNotes(const ConformanceState &state);

// The runner's own manifest entry reader, run selection and run file
// writer, which the profile selection self-check drives.
struct ProfileSelectionProbe {
	ManifestTest (*parse)(
		const QJsonValue &entry,
		QSet<QString> &ids) = nullptr;
	void (*select)(ConformanceState &state) = nullptr;
	QJsonObject (*file)(
		const ConformanceState &state,
		const QString &writtenBy) = nullptr;
};

// Main thread, pure: the probe's parse and selection of a literal profile
// entry, whose widths lack 390, beside a chat entry, in both themes: left
// `elsewhere` by a launch that does not name it, written without a width
// and with its surface; named, run in both themes as a profile run keyed
// "<id>|<theme>|profile", its incomplete entries carrying their surface
// and page and no width; named on a group's chat, left `elsewhere` by its
// kind's chat. One row, its name prefixed.
[[nodiscard]] WidgetOpsSelfCheckRow CheckProfileSelection(
	const ProfileSelectionProbe &probe);

// A completed profile run of literal readings for the run file model
// self-check, and that self-check's row over the written run |file|: the
// profile entry with its surface, measured width, verbatim checks and page,
// admitted on its first realtime application, and without the chat's
// load-view comparison, which the chat entry "auto/x" beside it keeps; and
// the file's notes, whose caption and zero-inset statements name chat runs
// (never every run) beside ProfileNotes()' inset rule for profile runs.
[[nodiscard]] ConformanceRun ProfileModelRun();
[[nodiscard]] WidgetOpsSelfCheckRow CheckProfileRecord(
	const QJsonObject &file);

// ---------------------------------------------------------------------
// The stages.

// The stages that bring a profile run's host up, from AppendRunStart() in
// place of a chat run's focus, injection and load show; the shared result
// wait follows them:
// - "<key>: open the bot's profile and wait for its full user": the
//   launch's chat must be a loaded, accessible bot of the fixture's
//   session; args.beforeProfileOpen, when set, runs; then, in the same
//   turn, the admission boundary: from here the bot's synchronous
//   PeerUpdate::Flag::FullInfo emissions are observed, the one
//   ApiWrap::gotUserFull() makes inside each application of a full-user
//   reply (Data::Changes' realtime stream, read through a test-only
//   accessor), so the control's own emission is never seen; then
//   Window::SessionNavigation::showPeerInfo() (instant, background
//   activation). The wait ends at the first such application (the read
//   the open started, or an in-flight one it joined), whatever the bot's
//   full-update time says, with exactly one Info layer of the bot's
//   profile in the fixture's window showing the native
//   Info::Profile::Widget, or with a profile widget of the bot's own, or
//   at the 20 s bound. The batched FullInfo notifications and that time
//   are only diagnostics: a notification still queued for a read applied
//   before the boundary admits nothing. Then the bot's full user must
//   carry no profile widget of its own.
// - "<key>: set the case as the bot's profile widget and wait for its
//   page": the entry's HTML packed as the server packs a payload
//   (PackWidgetPayload()), with its kind's flags and its first spec's
//   chat_data and public_data; the tap, an empty-override host watch and
//   the played bot armed under the page's key
//   GlobalMsgId{ FullMsgId(bot->id, MsgId()), session.uniqueId() } in the
//   run's fixture record; then UserData::setBotProfileWidget(), whose
//   stored value, with the revision the setter stamped, must carry the
//   case's definition (payload and flags), chat_data and public_data, and
//   is the run's installed value; from then on the bot's value is watched
//   synchronously, inside the setter that changes it, before Info's
//   queued refresh can build a page; then args.afterProfileSet, when set,
//   runs. The wait ends at the BotWidgetPage of that revision in the same
//   layer, with its runtime, or at kWidgetLayoutBound. The run's context
//   is the page runtime's own.
// Any failure is the run's notRun, by name ("not opened: ...", "not
// admitted: ...", "not set: ..."), and leaves it incomplete; one before
// anything was armed closes the profile at once (CloseProfileRun()). A
// new definition of the bot's value (a new revision), or none, while the
// run owns the key (a server update, a full-user reply, a campaign
// control) interrupts the run ("interrupted: ..."): it is recorded with
// the value found, the profile is closed at once, the value left in
// place, the tap and host watch disarmed, and the played bot disarmed
// after the close. A data-only change of the installed revision (other
// chat or public data), which the page and its host carry live, is no
// replacement: it interrupts nothing and is counted.
void AppendProfileRunStart(
	not_null<Runner*> runner,
	const std::shared_ptr<ConformanceState> &state,
	int index);

// From AppendRunActions(), for a profile run with actions: "<key>: start
// the actions", per manifest `tap` "action #<i> tap: keep the gap" (350 ms
// since the previous tap's last event) and "action #<i> tap: tap the
// target through the page", then "<key>: close the last action". A tap is
// performed only on a page whose first wait ended awaiting, whose runtime
// is Live and whose widget was not charged: the newest value's target
// centre in CSS px, in the page body's logical px at the current style
// scale, inside the visible viewport, where the top-level's own hit test
// finds the body; then a QpaMouseSequence press and release on the body,
// both of which the body must receive. Every other outcome is the
// action's named refusal, never a skip; any other action kind is refused
// page-action-unsupported. A chrome hit sends nothing: the page's chrome
// takes real actions (its Start button sends /start).
void AppendProfileRunActions(
	not_null<Runner*> runner,
	const std::shared_ptr<ConformanceState> &state,
	int index);

// The one lookup of |run|'s host the shared stages make (the result wait,
// the wait for done, their records and the log stage): its runtime, or
// null, and whether the host is still there, which "gone" ends a wait on.
// A chat run's host is its message: the list's own view's runtime of it
// (FixtureOwnRuntime()) and the item (WidgetFixtureItem()). A profile run's
// is its admitted page while it is still its wrap's content. Only reads.
[[nodiscard]] Tgw::Runtime *RunRuntime(
	const ConformanceState &state,
	const ConformanceRun &run);
[[nodiscard]] bool RunHostPresent(
	const ConformanceState &state,
	const ConformanceRun &run);

// The shared log stage's request and until for |run|'s host:
// RequestRuntimeLog() and RuntimeLogDecided() of test_widget_fixture.h
// with RunRuntime().
void RequestRunLog(const ConformanceState &state, const ConformanceRun &run);
[[nodiscard]] bool RunLogDecided(
	const ConformanceState &state,
	const ConformanceRun &run);

// From ReadView(), in the shared result wait's record, in place of a chat
// run's view: the page snapshot (the page's logical width, viewport and
// chrome bands at the current scale and what they give in CSS px, the
// runtime's width, max height, viewport, host viewport, content safe area
// and host content safe area, the live core's RendererSize and the core's
// own width and height), the core's CSS width as |run.width|, run.view's
// page, core, state and width, then the scheme the page's renderer was
// given, judged as a card's is (CheckWidgetTheme(): scheme-mismatch,
// scheme-unmeasured); a loaded, living run without a core is refused
// width-unmeasured. Only reads the page.
void ReadProfilePage(ConformanceRun &run);

// From ReadHeight(), in the log stage, in place of a chat run's card
// height: the page body's laid-out height in CSS px as |run.height| and
// the core's content height; a loaded run without a current page is
// refused height-unmeasured.
void ReadProfileHeight(ConformanceRun &run);

// Whether a tap was armed for |run|'s page key at any point, so the shared
// end stage removes it and waits for its hosts; false for a chat run.
[[nodiscard]] bool ProfileRunArmed(const ConformanceRun &run);

// The names of the shared end stages of |run| (AppendRunEnd()): "read the
// runtime log and the card height" and "remove the message and wait for
// its hosts", or for a profile run "read the runtime log and the page
// height" and "close the profile page and wait for its hosts".
struct RunEndNames {
	QString log;
	QString removal;
};
[[nodiscard]] RunEndNames RunEndStageNames(const ConformanceRun &run);

// The removal of a profile run, the same on the end stage ("end"), from
// Runner::onFinish ("onFinish"), at a failure before anything was armed
// ("open", "set") and at an interruption ("replaced"), once, and nothing
// for a chat run or one that opened and armed nothing: stops the
// full-user observation and the value's watch, hides the fixture window's
// layers at once (the profile's Info layer with them), clears the bot's
// profile widget only when it is still the revision this run installed,
// whatever data-only changes it got, preserving and reporting any other
// value or its absence, then disarms the tap and the host watch by the
// kept key and, when a tap was armed, marks the record removed so the
// shared barrier waits for the page's hosts. The played bot is disarmed
// by the caller, after it. Its outcome goes into the run's `page` extra
// and a CONFORMANCE_PROFILE row.
void CloseProfileRun(
	ConformanceState &state,
	ConformanceRun &run,
	const QString &path);

// From Runner::onFinish, before the fixture's release: CloseProfileRun()
// of every profile run.
void CloseProfileRuns(ConformanceState &state, const QString &path);

} // namespace Test::Conformance
