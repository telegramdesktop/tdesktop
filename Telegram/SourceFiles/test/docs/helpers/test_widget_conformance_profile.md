# test_widget_conformance_profile

[Harness guide](../../README.md) · [Helper index](README.md)

Type: Internal dependency.
Source contract: [test_widget_conformance_profile.h](../../test_widget_conformance_profile.h).

## Use when

Maintaining the profile cases of the
[widget conformance runner](test_widget_conformance.md): a manifest entry
with `"surface": "profile"` (widget-sandbox's `auto/46-profile-safe-area`,
`auto/47-profile-page-height` and `auto/48-profile-before-start`) runs as the
bot's profile page widget on the real Info profile screen,
`Info::Profile::BotWidgetPage`, instead of as a message of the launch's chat.
`CLIENTS.md` ("The bot's profile page") asks for exactly that, through the
client's profile screen, since no server call sets a bot's profile widget for
the test bot.

Its callers are the runner's translation units, through narrow calls at
their boundaries: in `test_widget_conformance.cpp`, `SelectRuns()` and
`AddRun()` take `ElsewhereReason()` and `PrepareProfileRun()`,
`AppendRunStart()` appends `AppendProfileRunStart()` in place of the chat
setup before the shared result wait, the shared waits and records read the
host through `RunRuntime()` and `RunHostPresent()`, `ReadView()` and
`ReadHeight()` hand a profile run to `ReadProfilePage()` and
`ReadProfileHeight()`, `AppendRunEnd()` names its stages with
`RunEndStageNames()`, removes when `ProfileRunArmed()` and closes with
`CloseProfileRun()`, `Runner::onFinish` calls `CloseProfileRuns()`, the
notes, omissions and totals take `RunWidthsText()`, `ProfileOmittedEntry()`
and `ProfileFocusNote()`, and the self-checks take
`CheckProfileSelection()` (with the runner's parser, selection and writer
as a `ProfileSelectionProbe`), `ProfileModelRun()` and
`CheckProfileRecord()`; `AppendRunActions()` of
`test_widget_conformance_actions.cpp` hands a profile run to
`AppendProfileRunActions()`; `InsertContextExtras()` and `ContextNotes()` of
`test_widget_conformance_context.cpp` add `InsertProfileExtra()` and
`ProfileNotes()`, and its `ParseManifestMessage()` reads the `surface`
(`ProfileSurface()`). Overlays use the runner, never this module: they
select the cases with the runner's `ids`, give the bot as its `chat` and,
for the evidence campaign's controls only, set its `beforeProfileOpen` and
`afterProfileSet` ([controls](#controls)).

## Preconditions and limits

- **Selection.** A profile entry runs only when the launch's `ids` names it;
  every other launch, an all-entry or a chat-only one, omits it with
  `elsewhere` true, `surface: "profile"` and no width in `omittedRuns`. Its
  `message` must be one spec of a profile kind (`profile-prestart` F/F/F or
  `profile` F/T/T as isCopy/canQuery/backgroundQuery, widget-sandbox's
  `WIDGET_MESSAGE_KINDS`); a profile surface without one, and a profile kind
  without that surface, make the entry malformed, as
  `scripts/conformance/lib.ts` pairs them. Its `widths` need not list 390.
  The `chat` is judged by its id at setup (a user's id), so a launch on a
  group omits the entry `elsewhere` by its kind's chat.
- **The bot.** `chat` is the bot whose profile page opens: loaded as a user
  in the fixture's session, a bot, accessible, available here
  (`computeUnavailableReason()` empty), with a full user that carries no
  profile widget of its own. A bot with one is refused, since its live page
  would build a host under the same page key before the case's. The page's
  chrome follows the bot: before Start a Start button band at the bottom,
  and the title pill's width follows the bot's name.
- **Window.** The fixture's one-column window is wide enough for an Info
  layer (`LayerWidget::MinimalSupportedWidth()`), so the profile opens as a
  special layer over the chat; the open requests no activation.
- **No server write.** The case is set with `UserData::setBotProfileWidget()`,
  the setter the server's `updateBotProfileWidget` handler calls, in memory;
  no MTProto envelope is built and no update state advances. The path sends
  nothing itself: opening the profile makes the product's own reads, the
  bot's `users.getFullUser` among them. Nothing sends Start, a message or a
  widget write.
- **Not measured.** Device safe areas other than the host defaults (all 0
  on the desktop), widths other than the layer's, stage crops and pictures
  of a page, and every action but a manifest `tap`.

## Minimal use

In the overlay, after the session and chats-loaded waits:

```cpp
Test::AppendWidgetConformance(runner, {
	.package = u"<absolute packages/conformance directory>"_q,
	.chat = <a Test bot's PeerId, without a profile widget of its own>,
	.output = u"<absolute directory, absent or empty>"_q,
	.framework = u"<the widget-sandbox tag>"_q,
	.engine = u"<the twidget pin, by its subject>"_q,
	.themes = { u"light"_q },
	.ids = {
		u"auto/46-profile-safe-area"_q,
		u"auto/47-profile-page-height"_q,
		u"auto/48-profile-before-start"_q,
		u"auto/01-html-elements-a"_q,
	},
});
```

The chat entry runs in the bot's private chat beside the profile cases, as a
same-launch control of the chat path. Read the `CONFORMANCE_PROFILE`,
`CONFORMANCE_ACTION` and `CONFORMANCE_RUN` rows and each run's `page` extra.

## Stages

A profile run's key is `<id>|<theme>|profile`. In place of a chat run's
focus, injection, load show, snapshot and pictures:

- `<key>: open the bot's profile and wait for its full user`: the bot is
  checked, `beforeProfileOpen` runs when set, and then, in the same turn,
  the admission boundary is taken and the bot's synchronous
  `Data::PeerUpdate::Flag::FullInfo` emissions are observed from there:
  `Data::Changes::peerUpdated()` fires each flag's realtime stream inside
  the call, and `ApiWrap::gotUserFull()` makes that call right after
  `Data::ApplyUserUpdate()` applied a full-user reply, the product's only
  `FullInfo` call for a user, so the emission is the application itself;
  the runner reads the private stream through the same test-only accessor
  as its [ownership](#ownership) watch. Then
  `Window::SessionNavigation::showPeerInfo()` opens the profile (instant
  animation, background activation). The control's own emission precedes
  the observation and is never seen. The wait ends at the first
  application after the boundary with exactly one Info layer of the bot's
  profile showing the native `Info::Profile::Widget`, or a widget of the
  bot's own, or at 20 s. `Memento::createWidget()` refetches the full user
  on every genuine open, and `ApiWrap::requestFullPeer()` joins a pending
  request, so the admitted application is the open's own read or an
  in-flight one it joined, the read whose answer would otherwise replace
  the case, whatever its time. The bot's full-update time
  (`PeerData::_lastFullUpdate`, which `PeerData::fullUpdated()` sets to
  `crl::now()` in `Data::ApplyUserUpdate()`) and the batched `FullInfo`
  notifications (`Data::Changes` delivers them in a later turn, coalesced
  per peer) are kept only as diagnostics: a notification still queued for
  a read applied before the boundary admits nothing, and neither an equal
  time (two applications within one millisecond) nor a coalesced
  notification can settle the order of a read and the boundary. A refused
  open closes the profile at once (`CloseProfileRun()`, path `open`).
- `<key>: set the case as the bot's profile widget and wait for its page`:
  the entry's HTML packed as the server packs a payload
  (`PackWidgetPayload()`, refused when it does not unpack to the file's
  bytes), with its kind's flags and its first spec's `chat_data` and
  `public_data`; the tap, an empty-override host watch and the played bot
  armed under the page key `GlobalMsgId{ FullMsgId(bot->id, MsgId()),
  session.uniqueId() }` in the run's fixture record, then the setter. The
  value the setter stored, with the revision it stamped
  (`BotProfileWidget::revision`), must have the case's definition (payload,
  `canQuery`, `backgroundQuery`: `sameDefinition()`) and its `chatData` and
  `publicData`, else the run is `not set: ...`; it is the run's installed
  value. From then on the bot's value is watched synchronously
  ([ownership](#ownership)), and `afterProfileSet` runs when set.
  `WatchBotWidgetChanges()` rebuilds the content in place (no second
  refetch) in a later turn; the wait ends at the `BotWidgetPage` of that
  revision with its runtime, as Info matches its page, or at
  `kWidgetLayoutBound`. The page is kept in a `QPointer` and read only
  while it is still its wrap's content. A failure before the arming closes
  the profile at once (path `set`).
- The shared `<key>: wait for the result, a death or a failure`, reading the
  page's runtime; its record takes the page snapshot below.
- With actions: `<key>: start the actions`, per `tap` `action #<i> tap: keep
  the gap` and `action #<i> tap: tap the target through the page`, then
  `<key>: close the last action` and the shared `<key>: wait for done after
  the actions`.
- `<key>: read the runtime log and the page height` (the shared log stage)
  and `<key>: close the profile page and wait for its hosts` (the shared
  removal and barrier, run whenever a tap was armed for the page's key).

## Ownership

The page's key, `GlobalMsgId{ FullMsgId(bot->id, MsgId()),
session.uniqueId() }`, is shared by every page of the bot, so a page of
another value would select the case's tap and host watch and be answered
by its played bot. From the set to its close the run watches the bot's
value inside the setter that changes it, by the installed value's
revision, as Info's page matches its own.
`UserData::setBotProfileWidget()` stamps a new definition (another
payload or flags) with a new revision and announces it, as it announces
a removal, with `Data::PeerUpdate::Flag::BotProfileWidget`:
`Data::Changes::peerUpdated()` fires each flag's stream synchronously
before it queues the batched notification that `WatchBotWidgetChanges()`
and Info's queued refresh act on, and the runner reads that private stream
(`_realtimeStreams` of its `_peerChanges`) through the test-only accessor.
A data-only change (the same definition, other chat or public data) keeps
the revision and sends no peer update, only
`BotInfo::profileWidgetDataChanges()`: the page is not rebuilt, its host
stays and gets the data live, so it is no replacement. It interrupts
nothing, the value stays the run's, and the run counts it
(`page.case.dataChanges`). A new revision, or none (an
`updateBotProfileWidget` update, a full-user reply, a campaign control),
interrupts the run in that call, before a page of it can be built, even
when the case's refresh is already queued: the run's `notRun`
becomes `interrupted: ...`, what the tap, host watch and played bot had
taken is kept (`page.replacement.holdingThen`), `CloseProfileRun()` (path
`replaced`) hides the layers at once (the queued refresh, guarded by the
destroyed content, never runs), leaves the new value in place and disarms
the tap and host watch, then the played bot is disarmed. The tap stays
with the run, so the end stage's barrier still waits for the case's hosts
before the next run arms the key.

## Taps

A tap is performed only when the first wait ended `awaiting` and the widget
did not die, after the runner's 350 ms gap (`kActionGap` of
`test_widget_conformance_actions.h`), on a page that is still current, whose
runtime is `Live` and whose widget was not charged. Its target is the newest
value's `targets[name]` centre (`TargetOf()`), in CSS px from the document's
top-left, turned into the page body's logical px at the current style scale:
the body is the scroll area's inner widget in document coordinates, which
`BotWidgetPage` maps back with `CssPoint()`. The point must lie in the
body's visible viewport (`scrollTop()` and the page's viewport height), and
the top-level's own `QWidget::childAt()` at it, the hit test Qt's routing
uses, must find the body: a point under the header's title or menu pill,
the navigation or Start/Open App button, the warning or another page chrome
is refused `chrome-hit`, anything else `target-covered`, and nothing is
sent then, since the chrome takes real actions (the Start button sends
`/start`). Then one `QpaMouseSequence` on the body delivers a left press and
release at that point and ends ([test_qpa_mouse](test_qpa_mouse.md)); both
deliveries must reach the body, by its `WidgetDescription()`. The trusted
widget events since the tap's mark are read at the next gap's end or the
close.

## Readings and refusals

Each run's `page` extra (completed and incomplete runs) beside
`surface: "profile"`:

| Field | Meaning |
| --- | --- |
| `bot` | The bot's peer id. |
| `open` | `requested`; `boundary` (`lastFullMs`: the bot's full-update time at the boundary, in ms from it, 0 or less unless a control set it ahead, null for a bot never read in full, a diagnostic; `controls`: the campaign controls that ran, `beforeProfileOpen`, `afterProfileSet`); `realtimeFullInfo` (the bot's synchronous `FullInfo` emissions since the boundary, each a full-user reply's application); `fullInfo` and `staleFullInfo` (diagnostics: the batched notifications delivered since the boundary, and those of them delivered while the full-update time had not moved past the boundary's); `admittedOn`, the realtime application the open was admitted on, null without one (`realtime`: its ordinal among those emissions, `appliedMs`: when it fired; diagnostics, never read by the admission: `markerMs`, the full-update time then, `markerMoved`, whether that time had moved past the boundary's, which a timestamp rule would have required, and `batchedBefore` and `staleBefore`, the batched notifications and stale ones delivered before it); `fullMs` (the admitted application's time), `layers` and `content` (the Info layers of the bot's profile and what the one showed at admission), `admitted`, `admittedMs`; every time from the boundary. |
| `case` | `set` (the setter kept the value), `revision` (the installed value's, which the setter stamped; null before it stored one), `dataChanges` (the data-only changes of that revision seen while the run owned the key, which interrupt nothing), `key`, `payloadBytes`, `canQuery`, `backgroundQuery`, `pageMs` (from the set to the admitted page), `page`, `runtimeKey` (the runtime's own `testKey()`), `keyMatches`, `htmlMatches` (`Runtime::matches()` with the case's file and the runtime's context). |
| `snapshot` | After the first result wait: `logical` (body width, viewport, `maxVisibleHeight`, scroll height and top, body height, `chromeTop`, `chromeBottom`), `css` (what they give in CSS px as `BotWidgetPage::refreshGeometry()` computes it: width, viewport floored to hundredths and cut at 4000, content safe area rounded up), `runtime` (state, `_width`, `_maxHeight`, `_viewportHeight`, `_hostViewportHeight`, `_safeArea`, `_hostSafeArea`), `liveSize` (the live core's `RendererSize`: width, viewport, max height, card width, scale, page flag), `core` (address, width, height) and `agrees` (the request against the page's own numbers). Data, never a refusal. |
| `replacement` | Null unless the run was interrupted ([ownership](#ownership)): `afterSetMs`, `during` (the run's progress then), `value` (the value found: `revision`, `payloadBytes`, `canQuery`, `backgroundQuery`, whether it has `chatData` and `publicData`; null for none), `preserved` (the run did not clear it), `holdingThen` and `holdingNow` (`factoriesSelected` of the tap, `hostsApplied` of the host watch, `botRequests` of the played bot, at the interruption and when the record is written: equal unless something acquired them after it). |
| `cleanup` | `path` (`end`, `onFinish`, `open`, `set` or `replaced`), the layers before and after and the pages left, `cleared` and `found` (`installed`: the installed revision, whatever data-only changes it got; `replaced`, `absent` or `bot-gone`), `disarmed`. |

The run's `width` is the core's CSS width, whatever it is (no
`width-mismatch`; 0 in a completed run and null in an incomplete one until
measured); `view` has no chat load-view comparison (`loadView`,
`viewChanged`): `page.case.page` and `page.snapshot.page` name the admitted
and the current page; `message.derived` is the page runtime's own context
(no chat type); `observed.height` is the body's laid-out height in CSS px;
`safeArea.caption` is null and `safeArea.applied` the content safe area
each construction of the page's host got, the chrome's measured insets,
which are permitted, never `safe-area-not-zero` (a loaded run without a
reading is still refused `safe-area-unmeasured`); the run file's notes
say so in their `profile insets:` note, and scope the caption and
zero-inset statements of the chat runs' note to chat runs. No
`chatFocused` is recorded and the focus total judges chat runs only (its
details count the profile runs, `profilePages`). Rows:
`CONFORMANCE_PROFILE` (stages `open`, `set`, `snapshot`, `replaced`,
`close`), `CONFORMANCE_ACTION` per action and `CONFORMANCE_ACTIONS`.

Refusals, each by name and never a skip:

- the run's `notRun`, which leaves it in `incompleteRuns`: `not opened: ...`
  (no session or controller, the chat no loaded user, no bot, inaccessible
  or unavailable), `not admitted: ...` (no synchronous application of a
  full-user reply after the boundary within 20 s, with the batched
  notifications and stale ones counted, a widget of the bot's own, not
  exactly one Info layer, a layer not showing the native profile, no page
  of the case within the layout bound),
  `not set: ...` (no bot, a payload that does not unpack, a stored value
  without the case's definition, chat data or public data) and
  `interrupted: ...` (a new definition or none while the run owned the
  key; a data-only change interrupts nothing);
- action refusals: `not-awaiting`, `not-live`, `target-unresolved`,
  `target-outside-viewport`, `chrome-hit`, `target-covered`,
  `input-not-delivered`, `receiver-not-body`, and `page-action-unsupported`
  for any action but `tap`; none goes into `skippedActions`, so the totals'
  action Check fails by name;
- runner refusals: `page-key-mismatch`, `page-html-mismatch`,
  `width-unmeasured`, `height-unmeasured`, `safe-area-unmeasured`, and the
  shared `scheme-mismatch` and `scheme-unmeasured`; a manifest stage of a
  page is `page-crop-unsupported`.

## Lifetime and cleanup

`CloseProfileRun()` is the one removal, from the end stage (`end`), from
`Runner::onFinish` (`onFinish`, after the taps' last readings were kept and
before the played bots' disarm and the fixture's release), at a refusal
before anything was armed (`open`, `set`) and at an interruption
(`replaced`), and runs once per run: it stops the full-user observation
and the value's watch, hides the window's layers at once
(`Window::Controller::hideSettingsAndLayer()`, which destroys the profile's
Info layer, its page and runtime), clears the bot's profile widget only while
it is still the revision the run installed (whatever data-only changes it
got), otherwise leaves it and Notes what it found, disarms the tap and the
host watch by the kept page key, and marks the record removed when a tap
was armed. The end stage runs for every run
whose key had a tap armed (`ProfileRunArmed()`), an interrupted one too:
it closes (a no-op once closed), then disarms the played bot, runs the
shared removal of the record, which finds nothing left to hide or destroy,
and waits for the page's hosts with the fixture's barrier
(`FixtureBarrierDecided()`), so the next profile run arms the same key only
after the earlier hosts finished; hosts that do not finish stop every later
run by name. A run refused before anything was armed closed its profile at
once, has no end stage and no barrier reading, and never aborts the
launch. The fixture's release disarms a record still armed. The run leaves the layer closed, the bot's
widget as before the run and nothing on the server; the window's focus is
whatever `MainWindow::destroyLayer()` leaves, which the next chat run's focus
stage sets again.

## Controls

`WidgetConformanceArgs::beforeProfileOpen` and `afterProfileSet` are the
evidence campaign's way to exercise the two lifetime controls
deterministically from the disposable overlay; an ordinary launch leaves
them empty. Each gets the run's key and the bot, on the main thread, and
may change the bot's model; the run records what followed, and
`page.open.boundary.controls` names the controls that ran. Pick the run by
its key, or give the control a launch of its own, since a control changes
that run's outcome. What `beforeProfileOpen` emits synchronously precedes
the open's observation; a `FullInfo` emission it posted to run after the
boundary would be taken as an application, so the open's recipes below
post none.

- **Stale-only rejection.** In `beforeProfileOpen`, call
  `bot->fullUpdated()` and then
  `bot->session().changes().peerUpdated(bot, Data::PeerUpdate::Flag::FullInfo)`:
  a full-user application that lands before the boundary, in the same
  turn. Its synchronous emission fires inside the control, before the
  observation starts, and its batched notification is still queued when
  the open starts its own read. Expected: `open.boundary.lastFullMs` 0 (or
  a few ms below); the stale notification delivered before the admission
  and admitting nothing (`staleFullInfo` 1 or more, `admittedOn`'s
  `batchedBefore` and `staleBefore` 1 or more); `realtimeFullInfo` 1 in
  the `open` row (the control's own emission is not counted) and
  `admittedOn.realtime` 1, the open's own read, with `appliedMs` its round
  trip; the case set after it and the run completing. An admission on a
  batched notification would have admitted the run on the stale one while
  the read was in flight, and the read's widget-free answer would then
  have replaced the case.
- **Joined in-flight read.** In `beforeProfileOpen`, call
  `bot->updateFullForced()` alone: the open's `requestFullPeer()` joins
  that pending request. Expected: the admission on `admittedOn.realtime`
  1, the first matching realtime application, then the case set after it
  and the run completing; as diagnostics, `staleFullInfo` 0 and
  `appliedMs` 0 or more, since the boundary and the reply can fall in one
  clock tick.
- **Same-tick post-boundary admission.** In `beforeProfileOpen`, call
  `bot->updateFullForced()` first, so a read is pending at the boundary and
  the open joins it, then the stale stamp and notification above. The
  joined read's reply is the application after the boundary, and only its
  synchronous emission decides the admission: its full-update time can
  equal the stamp's (a reply applied within the stamp's millisecond), and
  its batched notification can coalesce with the stale one, so neither the
  time nor the batched notifications can tell it from the stale read. To
  make that deterministic, restamp the time past the reply right after
  `bot->fullUpdated()`: set `PeerData::_lastFullUpdate` to `crl::now()`
  plus a minute through the overlay's own test-only private-member
  accessor; the reply's `fullUpdated()` then sets a time below the stamp.
  Expected: the admission on `admittedOn.realtime` 1, the first matching
  realtime application, then the case set after it and the run
  completing. The elapsed time, the marker readings and the batched counts
  are diagnostics: `appliedMs` 0 or more, since the boundary and the reply
  can fall in one clock tick; the restamped recipe is the controlled
  backwards-marker variant, with `boundary.lastFullMs` about 60000,
  `markerMoved` false and `markerMs` below `boundary.lastFullMs`, and the
  recipe without the restamp the equal-marker observation, `markerMs`
  equal to `boundary.lastFullMs` when the reply landed in the stamp's
  millisecond; in both, every batched notification counted stale
  (`staleFullInfo` equal to `fullInfo`, 1 when they coalesce). A rule on
  the full-update time would have left this run `not admitted: ...` after
  20 s, though its read was applied after the boundary.
- **Replacement while the key is armed.** In `afterProfileSet`, post
  `crl::on_main(&bot->session(), callback)` whose callback calls
  `bot->setBotProfileWidget()` with another definition, for example the
  current value with another `payload` or with `canQuery` and
  `backgroundQuery` flipped, or with `std::nullopt`: the
  case's batched notification is delivered first and
  queues Info's refresh, then the replacement lands while that refresh is
  still pending. Calling the setter in the control itself covers the
  earlier order, before Info saw the case. Expected: `notRun`
  `interrupted: ...`, a `CONFORMANCE_PROFILE` `replaced` row,
  `page.replacement` with the value (a `revision` above
  `page.case.revision`, or null for none), `preserved` true, `holdingNow`
  equal to `holdingThen` (no acquisition of the tap, host watch or played
  bot after the interruption), `page.cleanup.path` `replaced` and
  `cleanup.found` `replaced` (or `absent`), the bot still holding the
  replacement afterwards, and the end stage's barrier final (`tap.final`
  in the incomplete entry) before the next run arms the key.
- **A data-only change is no replacement.** The same callback with the
  current value and only another `publicData` (or `chatData`) keeps the
  definition: the setter keeps the revision and sends no peer update, and
  the page's host takes the bot's current data, live once it runs.
  Expected: no `replaced` row, `page.replacement` null,
  `page.case.dataChanges` 1 with `page.case.revision` unchanged, the page
  admitted and the run completing as without the control, and
  `cleanup.found` `installed` with `cleared` true.

## Verification

Executed: none yet; the module is new with
`2026/11/23/run-the-profile-conformance-cases-on-the-bot-profile-page`,
whose Debug campaign runs `auto/46`-`auto/48` and `auto/01-html-elements-a`
on a Test bot (proposed: `@SpamBot`, a bot without a profile widget). Every
launch's self-check stage runs the pure controls: the message context
self-check's kind row (`profile-prestart` and `profile` with their flags and
state) and malformed row (a `surface` that is not `profile`, a profile
surface without a profile kind, a profile kind without it); the profile
selection self-check (`CheckProfileSelection()`, the runner's own parser,
selection and writer: an unnamed entry left `elsewhere` without a width, a
named one run in both themes as `<id>|<theme>|profile` with its `surface`
and `page`, a named one on a group's chat left `elsewhere`); and the run
file self-check's profile row (`ProfileModelRun()` written by the shared
`RunFileObject()` beside the chat control run: the profile entry with its
surface, measured width, verbatim checks and page record, `admittedOn` a
realtime application, and without `loadView` or `viewChanged`, which the
chat entry keeps; the file's notes with the chat runs' caption and
zero-inset statements scoped to chat runs, none stating them for every
run, and the `profile insets:` note). The live open, set, tap and close,
the admission on the realtime application and the interruption are
measured only by that campaign, the lifetime controls through
[controls](#controls).

## Related guidance

[test_widget_conformance](test_widget_conformance.md) (the runner, its run
file, shared stages and totals), [test_widget_fixture](test_widget_fixture.md)
(the record, barrier and release),
[test_qpa_mouse](test_qpa_mouse.md), [test_widget_ops](test_widget_ops.md),
[test_widget_host](test_widget_host.md), [test_widget_bot](test_widget_bot.md).
