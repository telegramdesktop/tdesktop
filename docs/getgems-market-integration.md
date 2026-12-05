# External Getgems listings in the gift market (proposal)

The current Desktop resale list is server-owned (`payments.getResaleStarGifts`), with Fragment filtering and an existing `payments.buyStarGiftOnchain` flow. This proposal preserves those paths. It adds an optional, separate, read-only Getgems preview page to the self-recipient resale list and an opt-in source seam, disabled for every existing caller. It does not modify existing TL constructors, invent an active RPC, send a payment, embed an API key or turn an external listing into an ordinary Telegram invoice. The optional source now supports bounded continuation windows and exact view close; no active server adapter is provided.

## Upstream product change (checked 2026-12-01)

Telegram Desktop v7.4.6, published 2026-11-23, lists “On-chain gifts offers and sales from your Money section” as a native feature ([official v7.4.6 release](https://github.com/telegramdesktop/tdesktop/releases/tag/v7.4.6)). The latest checked release, v7.4.7 (2026-11-26), does not announce Getgems support ([official v7.4.7 release](https://github.com/telegramdesktop/tdesktop/releases/tag/v7.4.7)). This confirms a first-party on-chain gift market, but does not establish that Telegram Desktop imports Getgems listings, binds a Getgems listing version to a native purchase, or credits an externally purchased item as a Telegram-owned gift. Maintainers should evaluate the proposal against the new native flow and decide whether an external catalog still adds distinct value. This patch remains a disabled, read-only Getgems catalog proposal; it must not be described as the released native market or as an operational cross-market purchase/delivery feature.


The pinned proposal base is commit `f799b4f` (2026-11-28), three commits after the v7.4.7 release commit `85d5563`. The official [comparison](https://github.com/telegramdesktop/tdesktop/compare/85d55638476185e9af32aac888371ef9da06cfb9...f799b4f5261d82b36e64f1984f9527d305ec0f79) lists six changed paths in those three commits; none are gift-market files or paths in this proposal's patch manifest. Thus the pinned base already includes the released native on-chain gift market, and the known post-release changes through that base do not overlap this proposal. This source comparison does not establish compatibility with later unpinned development commits or replace a maintainer build/review.
## Proposed boundary

Telegram's authenticated server is the only catalog/quote/receipt source. It obtains provider data via Getgems' supported API, resolves canonical gift/collection identity, and maps a provider listing version to a short-lived opaque token. The client receives no arbitrary provider URLs, HTML, credentials or signing payloads from the catalog adapter. Keep both markets separately paginated; do not present a stale advert as executable or use a provider row for crafting.

Discovery and opening are separate from in-box fallback. The current native resale entry in `star_gift_box.cpp` is conditional on the native resale state and does not provide an enabled Getgems source. Telegram and Getgems must agree an authoritative entrypoint and eligibility signal for collections whose only available listings are external. The actual app must demonstrate an eligible provider-only collection can be discovered and opened without fabricating a native resale count or allowing a craft purchase. Unsupported collections must remain unavailable.

The disabled preview does not implement an in-place refresh interaction. Changing the native filter or account clears the current view, and an expired or unavailable view cannot be reused. A replacement needs a newly authorized opening; the production adapter and UI must explicitly define and test how to request that fresh view, without silently retrying an order or reviving stale terms.

Account scope and opaque identifiers are protected wire metadata, not public information. Do not expose raw Telegram account identifiers, order IDs or temporary view handles in analytics, crash reports, ordinary logs or URLs; use the approved authenticated channel, minimize retained data and agree cross-service privacy and retention rules. Local request tickets are never serialized.

The typed client model in `data/data_external_gift_market.h` has a bounded page (100 rows), stable account and collection IDs, slug, opaque version, advertised amount and expiry. A quote adds a unique order ID, fee, total and shorter expiry. Amounts are exact integer nano-units, not floats. In the reference JSON encoding IDs and amounts are canonical decimal strings; expiry is Unix seconds; tokens consist of ASCII letters, digits, underscore and hyphen (maximum 128 characters). The version-1 laboratory envelope explicitly identifies TON with scale 9, not an assertion of production TON/GRAM conversion. It binds capability (default off), kind, request identity and scope. Read-only catalog/quote/status/recovery request kinds are distinct from results and no submission kind exists. The partner must confirm currency semantics before activation. The quote expires in at most 120 seconds; the price/fee/total cap is 10^15 nano-units. Catalog rows omit image data until approved media handling is available.

The laboratory decoder `data/data_external_gift_market_json.h` uses Qt Core JSON, a 64 KiB payload limit, exact schema, checked unsigned/signed integer conversion, the JS-safe timestamp bound and compact sorted-key canonical representation. It rejects unknown fields, noncanonical numbers/strings, duplicate keys, expired quotes, other account scopes, unsupported versions/denominations/capabilities and mismatched typed observations. It is not a deployed API or a signature verifier. The Getgems fixture generator emits twenty cross-language records; `docs/getgems-market-json-test.cpp` decodes them with real Qt Core, checks all 30 state/evidence combinations, exact numeric bounds, versioned read requests/results and recovery status with/without compaction, and rejects malformed inputs.

The preview coordinator in `data/data_external_gift_market_preview.h` binds the opening session, active recipient, collection, query/filter and generation. A response is accepted only once for the current request, not after cancellation, a filter/account change, close, lock or timeout. Wall and monotonic time bound visibility; an invalid/backward clock expires the preview. Review also has a conservative monotonic deadline tied to the exact catalog view; repeated review of the same terms cannot extend it. Native and external outcomes are independent: native success does not wait for the provider, and valid external results can open even after native failure. Shared continuation logic checks opaque view identity, capacity, deduplication and one request in flight, with no fabricated native row. A pending close handoff retains the original scope and opaque handle and must be drained before starting a replacement view. Component tests use 250 synthetic rows and real Qt/RPL event-loop/lifetime checks, including completion destroying its owner. The source seam takes scoped wire metadata and opaque server handles; local identity/tickets do not go onto a network. Shared presentation displays exact advertised TON amounts without making unsupported fee claims; a reviewed quote is needed for the total. Quote/status presentation and monotonic revision reconciliation are exercised in the offscreen shared-model Qt Widgets component, not wired as an actual native payment route. Temporary status unavailability is distinct from a persistent reconciliation discrepancy; a reliable current reply may clear a transient failure without discarding trusted status or hiding a contradiction. Status-only recovery and unresolved reconciliation display the canonical order identifier without invented recipient, price, fee or total, and do not imply completion. Old view text is cleared on invalidation. The component tested narrow layout and long canonical identifiers. The reference does not prove whole-app behavior, localization or accessibility; build and actual UI validation remain required.

Catalog windows require distinct gift and listing-version identities within each window; the client also checks cross-window identity. An empty eligible catalog window may have a continuation because provider rows may be filtered. In contrast, an unresolved-order recovery page with a continuation must contain at least one item; an empty recovery page is valid only when complete. The laboratory codecs and client validators use the same rules.

The local read-only quote request ticket now binds request generation, exact selected listing, query and current view identity before the callback can be accepted. The same public rows in a replacement view do not make an old callback current. Each pending quote read has its own five-second monotonic lifetime and nondecreasing valid clock samples. Expiry retires the pending read without changing the catalog or an independent review lease; a fresh explicit read still requires the live catalog and a matching new response. This is a shared model/component primitive, not an enabled native quote request or payment action.

The offscreen component distinguishes a current read-only quote review from recorded order terms with a local typed presentation purpose. Once an order status has been read, the saved price, fee, total and quote expiry are explicitly labelled as recorded terms, not a current payable amount, even when the status is current. The historical amounts remain qualified during status refresh or reconciliation. Compacted or otherwise status-only presentations have no financial fields. Russian and English component checks cover this distinction; the purpose is not serialized and no native payment controls or actual application presentation are enabled.

Required partner contract: authenticate the account independently of a client-supplied ID; return current provider price/version, identity, payment and delivery terms. Server-confirm the exact reviewed quote, recipient, expiry, fees and final total atomically. A new quote requires explicit review if anything changes. Reject unsupported on-chain or off-chain fulfillment profiles. Prefer existing wallet approval and existing on-chain purchase transport once the Telegram team defines a provider/version-bound operation. Never route an unverified Getgems advert to the existing slug-only purchase method. Server-side quote creation, confirmation and idempotent status reconciliation still need implementation and a negotiated wire schema.

## Settlement and delivery

Persist a reviewed order durably before submitting the confirmed payment. Use an authenticated account-scoped idempotency key, reconcile uncertain operations after a lost response, and never blindly retry a payment or a delivery. The reference state model is `intent -> uncertain -> paid -> delivered/refunded`, or `intent -> cancelled`. Before any hypothetical submission, persist the uncertainty marker; cancellation is safe only before it, and time alone cannot release an unresolved order. The typed evidence graph separates submission/cancel, exact payment, native Telegram ownership and refund, binds the explicit account/gift/quote and relevant event references, and rejects skipped/contradictory transitions. Journal replay is idempotent; it never authorizes a second charge. Payment completion is not delivery; profile hosting, wallet transfer, provider response and `reportGiftPurchase` do not prove native ownership. Delivery/refund can settle after quote expiry. The narrow synthetic full-refund amount rule is not production fee policy. A production adapter must authenticate authoritative observations and resolve missing intermediate events. A compacted terminal status exposes no historical quote and cannot be treated as fresh purchase authority.

## Offline request and response integration

The Qt reference now generates typed canonical read requests for catalog opening/continuation, a selected listing's quote, order status and recovery. The quote request comes from the current retained catalog handle and exact gift/version. Capabilities are disabled by default; the request never contains a price, private provider binding, payment payload, or local view pointer.

The companion Getgems in-process reference service handles these same four requests against the existing validated models. Its synthetic gateway transcript is consumed by the Qt component check: the client reconstructs each request using the returned catalog handle, continuation, selected listing or order ID, compares canonical bytes, and decodes each matching reply. The fixture demonstrates paid, delivered and compacted status using synthetic journal state only; it does not initiate a purchase or prove external delivery. Neither runtime network transport nor a native payment path is enabled.

The separate recovery coordinator in `data/data_external_gift_market_recovery.h` retains a bounded, collection-scoped live scan of unresolved orders. It binds a single pending request to the unlocked account/session, uses the existing opaque continuation, and distinguishes complete, limited, loading and unavailable scans. Selection retains the scoped observed nonterminal status and revision locally; the wire still carries only the typed order ID. The presenter requires the same current enabled/unlocked context on handoff and subsequent status requests, callbacks and presentation. Summary state is only a consistency floor, never full order, amount or delivery evidence. The separate status read must match the order and scope and agree with the observed revision and progression branch; an older read remains unavailable. Compatible forward terminal compaction after a known nonterminal recovered state retains only identity and status. Status reads have a five-second monotonic pending lease; invalid or backwards clock samples invalidate that request, never erase an already recorded order, and require a fresh read. Catalog sorting and an expired quote do not determine recovery scope. Cancellation, account/session change or the local scan cap hand off the original continuation for cleanup. The caller must supply independently verified current recovery context and clear presentation on lock; no authenticated native adapter is wired. This component is not an account-wide or exhaustive purchase history and has no effect on order settlement.

Each newly started local catalog, quote, status or recovery request has a distinct opaque request identity. It is separate from the catalog view identity and is never serialized. State owners cannot be copied or moved to duplicate a pending operation. This protects the model's callback ownership during independent local views; it does not authenticate a remote response. The approved native adapter must still bind the authenticated service response and supply the current account/lock context.

A local recovery selection also belongs to one active scan and retains the observed row. The status handoff revalidates the live coordinator, scan identity, current scope and session, retained row and scan lease. Closing, replacing or expiring that scan requires a fresh selection before opening another detail read; a detail read already bound to the unlocked account remains independent of the list and keeps its own request/clock checks. The scan identity is never part of the order-status request. The offscreen status panel labels any retained historical status as last known, its current relevance unconfirmed, while a refresh is pending, the current read is unavailable or reconciliation is needed. A response behind an already observed revision cannot confirm current status. The reconciliation warning comes first; refreshing and unavailable states never imply a fresh confirmation. The Russian and English component copy exercise this presentation contract; actual application localization and behavior remain unverified.

For the future trusted native source adapter, a response that has not been adopted by the current receiver has no receiver-owned handle yet. The adapter contract must explicitly reclaim rejected, cancelled and undelivered results with the original authenticated scope, including a result arriving after the receiver is destroyed. The receiver closes only its retained adopted view; it must not use a handle from a rejected reply as cleanup authority. The current disabled source seam does not implement a production adoption acknowledgement or authenticated cleanup transport, so these are required integration lifecycle checks.

## Joint product milestones and acceptance

This proposal covers the Desktop half of **Propose Telegram-native gift purchase and delivery protocol**. The intended user journey is discover a Getgems listing in Telegram's market, review the exact terms, explicitly approve purchase, receive native gift ownership on the authenticated account, and recover the order independently of its original catalog view. The following proposed responsibilities and acceptance criteria require agreement by both teams; the local component checks do not establish the external results.

| Milestone | Proposed owners and required external result |
|---|---|
| Eligible catalog | Telegram and Getgems approve the native-credit asset profiles, authoritative collection/item/media mapping and authenticated source. Actual UI identifies Getgems, shows eligible listings and distinguishes loading, empty, capped, continuation and unavailable states without blocking the existing native/Fragment/craft routes. Provider listing order, filter and count semantics are separate until explicitly negotiated: the current read seam supplies the collection and continuation, not a provider sort/filter instruction. |
| Reviewed terms | Telegram and Getgems supply a version-bound authoritative quote, verified recipient and actual read-only review. Show gift, provider, currency, price, fee, total and expiry; cancellation makes no commitment; changed terms/expiry require explicit renewed review. Do not equate native Stars and TON without an approved denomination contract. |
| Purchase | Both settlement teams agree authorization, funding, atomic limits on approved price/total, reservation, idempotency and refund/finality policy; a real checkout operation is still required. Test explicit approval, no commitment before approval, no duplicate debit and reconciliation rather than blind retry of an uncertain order. |
| Native delivery and recovery | Telegram ownership and Getgems fulfillment provide actual authoritative recipient/gift evidence and status/history. A payment alone or wallet/profile-hosted NFT is not native gift credit. Separate paid-pending-delivery, delivered and refunded states; test reopening an unresolved order without the catalog, account change, lock, unavailable/late replies and accurate historical terms. The current recovery model is scoped to a collection; account-wide history needs an approved contract. |
| Release readiness | Telegram client QA and both partner teams demonstrate the above in supported application builds and an approved sandbox with test assets, including native-market regression, cancellation, lost-answer recovery, localization and accessibility. An independent financial/security audit is required for activation. Local Qt/RPL and Node reference checks are component evidence only. |

## Future adapter thread and lifetime contract

The disabled `GetgemsPreviewSource` seam and its native receiver are UI-thread-only. A production adapter must marshal worker completions to the Telegram UI thread, serialize producer events, cancellation and view close, honor subscription destruction, and avoid re-entering the receiver from cleanup. The local coordinator's identity and expiry checks do not provide cross-thread synchronization. Before activation, demonstrate in the actual app that worker completion, cancellation, account switching and destruction cannot update a retired UI or acquire an orphaned view. The current component tests are single-threaded Qt/RPL lifecycle evidence, not proof of a real adapter's dispatch or concurrency behavior.

## Reproduce the offline component checks

These are standalone component programs, not a Telegram Desktop build. Use a C++20 compiler and Qt Core/Widgets; the RPL lifecycle program additionally needs the `rpl`, `base` and Microsoft GSL include roots. The proposal's Desktop base `f799b4f` pins `11b92f816e99bbe085641a61a6db917e49bdd22c` (RPL), `d3701cfd730f5463e441ec5bdc9ab78d0f0a6ef9` (base) and `87f9d768866548b5b86e72be66c60c5abd4d9b37` (GSL). Use those exact revisions rather than the older standalone source archives used in early local checks. The checked Windows environment uses Qt 6.11.2, Clang 23.1.4 for the static reference, GCC 16.2.0 for the Qt programs, and Node 24.15.0 for the companion fixtures. Builds and tests in other environments remain unverified. Keep assertions enabled (do not define `NDEBUG`). No Telegram login, external API or payment is needed.

From the companion Getgems proposal's repository root, run `node --test --test-concurrency=1 docs/telegram-market-integration/*.test.mjs`. Generate the two JSONL files by running `node docs/telegram-market-integration/wire-fixture.mjs` and `node docs/telegram-market-integration/gateway-fixture.mjs`, capturing each stdout as UTF-8 (without a BOM). The first contains 20 synthetic wire records; the second contains eight matching request/response pairs. Pass both file paths, in that order, to the JSON component executable.

Build the following translation units independently from the Desktop repository root. Link the same installed Qt libraries used by the headers, add `Telegram/SourceFiles` to the Qt include search path, and use the Qt runtime/plugin directory belonging to that installation (on Windows, Qt's bin on `PATH` and its plugin root in `QT_PLUGIN_PATH`). The tested compiler flags were `-std=c++20 -Wall -Wextra -Werror -O0`; Qt programs also used `-DQT_NO_CAST_FROM_ASCII -DQT_NO_CAST_TO_ASCII`. RPL additionally used `-D_DEBUG` and `-isystem` for the QtCore include directory and the corresponding submodule roots `Telegram/lib_rpl`, `Telegram/lib_base`, `Telegram/ThirdParty/GSL/include`. The Windows reference executable was linked statically.

| Source under `docs/` | Libraries / execution | Expected successful result |
|---|---|---|
| `getgems-market-reference-test.cpp` | Standard C++; no arguments | Client component checks passed |
| `getgems-market-json-test.cpp` | Qt Core; wire JSONL and gateway JSONL paths | Qt JSON cross-language component checks passed |
| `getgems-market-preview-test.cpp` | Qt Core, Gui, Widgets; `QT_QPA_PLATFORM=offscreen`; no arguments | Preview, read-only order presenter, recovery and offscreen label checks passed |
| `getgems-market-row-cleanup-check.py` | Python 3, GCC, pinned GSL include directory; explicit local source/compiler/include inputs | Exact preview cleanup lambda: original value-copy negative compiler control, corrected const-reference cleanup assertions |
| `getgems-market-opening-rpl-test.cpp` | Qt Core, matching RPL/base/GSL headers; no arguments | RPL lifecycle and Qt event-loop component checks passed |

Require exit code zero from each executable and fixture generator, not just a successful compilation or console message. The Node suite must finish with zero failures, cancellations or skips. Run the actual application build and native market regression separately; these component programs cannot demonstrate actual UI behavior, authenticated service interaction or delivery.

## Repository compatibility review

The official Python staged rules originally obtained from `fe59d02` and the two exact pinned parser requirements were executed against an isolated staged index at the proposal base. All seven rule input Git blobs are unchanged at the subsequently observed `dev` revision `1b35e2f`; the official comparison reports no touched-path overlap. This is a localized static-rule check, not a complete checkout or build at the later head. Initial execution returned 711 diagnostic lines, reduced to 98 in the earlier follow-up. The final formatting pass resolved the remaining findings, including narrow include ordering, layout and equivalent adjacent literal splits. Detailed safety and test reasoning was moved into the appendix below, with the critical UI-thread and native-transaction boundaries still noted inline. The official Python stage returned exit 0 with no diagnostics. The optional compiled style plugin, actual compile database and full native application verification remain separate requirements. Do not equate the Python stage, component build or manual width approximation with full current-head rule compliance.

At the later 2026-12-01 assurance review, the observed official `dev` head `1b35e2f82facfa8a0417921e186f63ea0452e13a` is 42 commits ahead of the pinned proposal base. The [comparison](https://github.com/telegramdesktop/tdesktop/compare/f799b4f5261d82b36e64f1984f9527d305ec0f79...1b35e2f82facfa8a0417921e186f63ea0452e13a) reports no changed-path overlap; all three existing modified base files (`lang.strings` and the resale box `.cpp` and `.h`) have identical Git blobs. The later upstream fixes include native wallet handoff cleanup and Mini App passcode-lock handling; they are not implemented or modified by this disabled read-only provider proposal. The offscreen harness uses explicit smart-pointer ownership transfer. The earlier approximate width scan of 713 long added lines was reduced to zero by the completed formatting passes. This scan does not replace the official static checker; the passed isolated Python stage and the blocked full configured later-head plugin and application build remain distinct.

## Activation prerequisites

- Telegram adopts an authenticated, provider-specific catalog/quote/status contract and approved UI/transport integration; Getgems provides permitted partner access and exact fulfillment semantics, including which assets can become Telegram-owned gifts.
- Confirm atomic reviewed-price enforcement, funds and fee rules, recovery and settlement under finality/reorg, signed/verified server evidence, durable unique order handling, privacy/retention and access control. Keep keys on appropriate servers/wallets; no secrets in client builds.
- Actual Debug build and real app demonstration on supported clients with synthetic or approved test assets; regression of native and Fragment markets, account switching, cancellation/late callbacks, pagination, unavailable provider, accessibility and localized copy. Independent financial and security review before enabling purchases.

This is a client foundation and integration proposal, not a complete purchase feature. No real transactions were attempted. See the companion Getgems proposal for the reference validator and reconciliation tests.

## Detailed safety and test rationale

The explanatory text below is kept with the proposal rather than duplicated in inline implementation comments. Each entry identifies its original source path and the nearby declaration or statement as it appeared in the preceding reviewed patch. The historical phrase 'public' refers to typed wire fields, not unrestricted disclosure: account, order and view identities remain protected metadata. No entry is a production authorization or proof of a real operation.

### `Telegram/SourceFiles/boxes/star_gift_resale_box.cpp`

- Near `if (options.getgemsSource || options.getgemsPreview) { const auto openingQuery = PreviewQueryFor(` (previous patch line 724):
  > An external advert must never enter the native invoice or craft list.

### `Telegram/SourceFiles/boxes/star_gift_resale_box.h`

- Near `std::function<rpl::producer<std::optional< Data::ExternalGiftMarket::CatalogWindow>>(` (previous patch line 34):
  > This UI seam is main-thread only. The adapter must serialize load,
  > producer events, cancellation and close on the UI thread, marshal
  > worker results before delivery and honor destruction of lifetimes.
  > Cleanup must not synchronously re-enter the receiver or deliver
  > concurrent callbacks from a worker thread.
  > The trusted source owns any temporary view it creates until the receiver
  > adopts the response. The future adapter must define how rejected,
  > cancelled or undelivered results are reclaimed using the original scope;
  > a handle in a rejected response is not authority for the receiver to
  > close another view. Retained adopted views are closed by the receiver.

- Near `explicit operator bool() const { return bool(load) && bool(close); } };` (previous patch line 48):
  > An opted-in source must support both window continuation and cleanup.

### `Telegram/SourceFiles/data/data_external_gift_market.h`

- Near `struct CatalogReadRequest { std::string handle;` (previous patch line 51):
  > Only public, read-only request terms; there is no submission request.

- Near `struct RecoveryItem { std::string order;` (previous patch line 84):
  > Collection-scoped read-only recovery rows, not purchase or delivery proof.

### `Telegram/SourceFiles/data/data_external_gift_market_json.h`

- Near `[[nodiscard]] inline std::optional<QByteArray> DecodeEnvelope( QByteArrayView utf8,` (previous patch line 403):
  > The wire envelope is local v1 only; not an adopted Telegram API.

- Near `[[nodiscard]] inline std::optional<QByteArray> WriteReadRequest( Scope scope,` (previous patch line 497):
  > Used only by the typed read-only builders below. Reuse the receive-side
  > schema validation so the outgoing and incoming canonical formats agree.

### `Telegram/SourceFiles/data/data_external_gift_market_preview.h`

- Near `struct ReadTicketIdentity final {};` (previous patch line 53):
  > Unique local request identity. It owns no session, financial or provider
  > data and is deliberately absent from every public read request.

- Near `struct PreviewViewIdentity final {};` (previous patch line 69):
  > A local identity with no catalog or session data. A reviewed quote belongs
  > to one opening of one view, not merely to matching public scope or rows.

- Near `const auto remaining = (quote.expiresAt - _started.unixSeconds - 1) * 1000` (previous patch line 304):
  > Wall time is second-granularity. Subtract one second, then keep the
  > greatest observed wall lead relative to the original monotonic clock.
  > A repeated review can never extend the deadline inside this view.

- Near `_maxWallLead = std::max( _maxWallLead,` (previous patch line 372):
  > Both operands are nonnegative and bounded by validClock()/the lease;
  > kMaxTimestamp*1000 fits int64_t. Remember the largest wall lead even
  > if later wall samples advance more slowly than the monotonic clock.

- Near `enum class OrderPresentationPurpose { StatusOnly, QuoteReview, RecordedTerms };` (previous patch line 453):
  > Presentation-only distinction. Recorded terms describe an already observed
  > order, never a current payable quote. No purpose is sent to the provider.

- Near `struct RecoveryQuery { Scope scope;` (previous patch line 500):
  > Recovery has its own unlocked collection/session context. Selection is a
  > local handoff of an observed row, not order evidence or wire authority.

- Near `struct RecoveryScanIdentity final {};` (previous patch line 525):
  > Local scan identity, deliberately absent from every wire request.

- Near `[[nodiscard]] inline bool CompatibleRecoveryStatus( Status observed,` (previous patch line 539):
  > A numeric revision alone does not identify a branch of the order state graph.
  > Recovery summaries can constrain a later read, never prove a transition.

- Near `if (!checkStatusLease(now)) return std::nullopt; _statusStarted = _statusLast = now;` (previous patch line 726):
  > An explicit retry starts a new read, not a new order. The old ticket
  > cannot survive a failed clock sample or be reused for the replacement.

- Near `_statusUnavailable = true; return StatusAcceptance::Ignored;` (previous patch line 789):
  > An older response cannot make the last accepted status current.

- Near `return OrderPresentation{ _order, {}, {}, {}, {}, {}, 0, {}, OrderPresentationPurpose::StatusOnly, true,` (previous patch line 885):
  > The older full read is retained privately, but it no longer agrees
  > with the latest observed summary. Do not present it as current.

- Near `return OrderPresentation{ _order, {}, {}, {}, {}, {}, 0, _status, OrderPresentationPurpose::StatusOnly, _statusUnavailable,` (previous patch line 893):
  > Unknown or compacted status has an explicit order identity, never
  > fabricated amounts or a fresh-looking review of historical terms.

- Near `[[nodiscard]] bool checkQuoteLease(PreviewClock now) { if (!_quoteTicket) return false;` (previous patch line 957):
  > This pending quote read is separate from the catalog and any eventual
  > accepted review lease. Retirement cannot invalidate or extend the catalog.

### `Telegram/SourceFiles/data/data_external_gift_market_recovery.h`

- Near `class RecoveryCoordinator final { public:` (previous patch line 38):
  > Bounded, live status scan only. A complete scan is not an immutable or
  > exhaustive history. Read status separately when selecting an observed item.

- Near `[[nodiscard]] std::optional<ClosedRecoveryContinuation> takeClosedContinuation() {` (previous patch line 174):
  > This is an out-of-band cleanup handoff to an eventual trusted adapter,
  > not a new wire request. The owner of a rejected/undelivered response
  > remains responsible for closing the continuation in that response.

- Near `if (!coordinator.matchesSelection(selection, recoveryCurrent, now)) { return std::nullopt;` (previous patch line 297):
  > An asynchronous selection belongs to its exact, still-current recovery
  > scan. A closed or replaced scan cannot initiate a new status read. An
  > already bound read uses its own live account context and pending lease.

- Near `if (_status && _revision) { if (*_revision < _recoveryFloor->revision) _statusUnavailable = true;` (previous patch line 313):
  > Keep the full status only as an already observed result. A new summary
  > does not update it and cannot itself prove payment or delivery.

### `docs/getgems-market-gateway-test.h`

- Near `inline void CheckGatewayTranscript(const char *path) { using namespace Data::ExternalGiftMarket;` (previous patch line 10):
  > Node generated all of these replies by executing the ordinary synthetic
  > reference read service. Reconstruct the accepted requests from the C++
  > client model's own state, not from copied provider-side request bodies.
  > This is an offline exchange component check, not an actual Telegram UI or
  > payment integration.

- Near `OrderPresenter recovered; RecoveryCoordinator recoveryScan;` (previous patch line 121):
  > Simulate recovering status without retained client catalog or review.

### `docs/getgems-market-opening-rpl-test.cpp`

- Near `struct Owner { rpl::lifetime lifetime;` (previous patch line 31):
  > Real RPL and Qt event loop with synthetic source producers and owner.
  > The native widget preflight calls the very same OpeningCompletion.

### `docs/getgems-market-preview-test.cpp`

- Near `return warning.isEmpty() ? state` (previous patch line 73):
  > An accepted historical result must never look like a current result
  > when an independent status read is pending, unavailable or needs reconciliation.

- Near `const auto empty = recovery.begin(query, start); assert(empty` (previous patch line 455):
  > An empty completed scan is different from an unavailable scan.

- Near `const auto closing = recovery.begin(query, start); assert(closing` (previous patch line 473):
  > Closing or switching accounts clears the status rows and hands off only
  > the original scope/continuation to the adapter for cleanup.

- Near `const auto partial = recovery.begin(query, start); assert(partial` (previous patch line 512):
  > Ordinary next-page failure clears the stale list and retains the scoped
  > cleanup handoff; the next opening is an explicit new read.

- Near `auto page = recovery.begin(query, start); for (auto i = 0; i != 20; ++i) {` (previous patch line 538):
  > A normal long scan is explicitly limited at the local page boundary.

- Near `const auto lease = recovery.begin(query, start); assert(lease` (previous patch line 564):
  > A scan's lease is not reset when a page arrives.

- Near `OrderPresenter presenter; const auto first = presenter.beginRecoveredStatus(` (previous patch line 632):
  > The observed recovery row supplies no payment or full-order status yet.

- Near `recovery.cancel(); assert(!recovery.matchesSelection(*selected, query, start));` (previous patch line 641):
  > Closing the ordinary list does not cancel its independently opened
  > status detail; the list no longer supplies new selections.

- Near `assert(presenter.acceptStatus(*first, current, intent, start, query) == StatusAcceptance::Ignored);` (previous patch line 652):
  > A normal status read may be behind the collection scan; refresh instead
  > of presenting an older observation or deriving full status from a list.

- Near `assert(CompatibleRecoveryStatus(Status::Intent, Status::Cancelled)); assert(CompatibleRecoveryStatus(Status::Uncertain, Status::Paid));` (previous patch line 680):
  > Status revision does not by itself identify a compatible branch.

- Near `const auto delayed = presenter.beginStatus(current, quote.order, { 1001, 1000 }, query);` (previous patch line 687):
  > A pending read expires independently of the order/quote. A normal new
  > read can see an order which completed and compacted while disconnected.

- Near `OrderPresenter lockedPresenter; const auto reopenClock = PreviewClock{ 1008, 8000 };` (previous patch line 739):
  > The caller must pass the live context on each recovered status callback.

- Near `OrderPresenter history; assert(history.restore(current, quote, *paid.progress, { 1120, 120000 }));` (previous patch line 770):
  > A historical order is not expired by quote expiry. A backwards clock
  > while refreshing, however, marks only that read unavailable.

- Near `{ PreviewCoordinator pendingCatalog;` (previous patch line 1300):
  > An ordinary quote read has its own five-second pending lifetime. A
  > timeout does not close the still-current catalog or shorten a later,
  > successfully accepted review. The user can retry explicitly.

- Near `const auto corrected = pendingPresenter.beginQuote( pendingCatalog,` (previous patch line 1346):
  > A clock correction observed while another read is pending retires that
  > read. The existing catalog remains intact until independently checked.

- Near `PreviewCoordinator leaseModel; const auto leaseTicket = leaseModel.begin(q, start);` (previous patch line 1383):
  > The local read-only review expires on both clocks, including the
  > conservative second-granularity margin. A newer sample with smaller
  > wall lead and repeat review must not lengthen an established lease.

- Near `assert(!leaseModel.begin(q, start)); CheckClosed(leaseModel, scope, "lease-handle");` (previous patch line 1417):
  > only quote expired, not catalog

- Near `assert(ReviewQuote(leasePresenter, leaseModel, q, quote, { 1000, 3 })); assert(!leaseModel.begin(q, { 1000, 4 }));` (previous patch line 1431):
  > same rows, different opening

- Near `assert(!leasePresenter.visible(leaseModel, q, { 1000, 8 })); CheckClosed(leaseModel, scope, "handle-1");` (previous patch line 1443):
  > invalid backwards wall sample

- Near `presenter.clear(); const auto longOrder = std::string(128, 'Q');` (previous patch line 1720):
  > The read-only status view always names the queried order, including the
  > first unavailable response and a compacted status with no quote fields.

- Near `assert(!presenter.visible(model, q, { 1120, 120000 })->statusUnavailable); presenter.failStatus(*currentStatus, q, statusClock);` (previous patch line 1739):
  > late completion must not affect new request

### `docs/getgems-market-reference-test.cpp`

- Near `#include "../Telegram/SourceFiles/data/data_external_gift_market.h" #include <cassert>` (previous patch line 1):
  > Standalone component validation of the typed protocol model.
  > Does not launch Telegram or use accounts, wallets or network access.
