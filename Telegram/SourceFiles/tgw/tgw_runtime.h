/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/weak_ptr.h"
#include "tgw/tgw_media.h"

class HistoryItem;
class UserData;
struct GlobalMsgId;

namespace HistoryView {
class Element;
} // namespace HistoryView

namespace Images {
struct CornersMaskRef;
} // namespace Images

namespace Main {
class Session;
} // namespace Main

namespace twidget {
class SandboxHostedChannel;
class SandboxResources;
struct WalletCall;
struct WidgetContext;
struct WidgetData;
class WidgetHost;
struct WidgetRequestOutcome;
struct WidgetTheme;
} // namespace twidget

namespace Tgw {

class Bridge;
class RendererCore;
struct HostedDecision;
struct HostedRun;
struct HostedWithdrawal;
struct MessageMemory;
struct RendererCut;
struct RendererSize;

inline constexpr auto kMaxLogLine = 240;

enum class HeightChange : uchar {
	Own,
	Client,
};

enum class ResizeAnchor : uchar {
	Top,
	Bottom,
};

struct HeightLayout {
	int serial = 0;
	int height = 0;
	HeightChange change = HeightChange::Client;
	ResizeAnchor anchor = ResizeAnchor::Top;
};

struct ContentSafeArea {
	int top = 0;
	int bottom = 0;
	int cornerLeft = 0;
	int cornerRight = 0;

	friend inline bool operator==(ContentSafeArea, ContentSafeArea) = default;
};

struct RuntimePage {
	not_null<UserData*> bot;
	not_null<QWidget*> widget;
	Fn<bool()> preparing;
	Fn<bool()> current;
	Fn<void()> cursorChanged;
};

struct RuntimeDescriptor {
	HistoryView::Element *view = nullptr;
	HistoryItem *item = nullptr;
	QByteArray html;
	MessageContext context;
	Fn<void()> resize;
	Fn<void()> repaint;
	Fn<void()> heavyChanged;
	std::optional<RuntimePage> page;
};

class Runtime final : public base::has_weak_ptr {
public:
	enum class State : uchar {
		Idle,
		Waiting,
		Constructing,
		Live,
		Released,
		Stopped,
		Failed,
	};

	explicit Runtime(RuntimeDescriptor &&descriptor);
	~Runtime();

	[[nodiscard]] static bool IsQuitPrevent();
	[[nodiscard]] static bool IsExitPrevent(Fn<void()> retry);
	static void Finish();
	static void StateChanged(
		const base::flat_set<not_null<HistoryItem*>> &items);
	[[nodiscard]] static auto WatchingOnScreen()
	-> std::vector<not_null<HistoryItem*>>;
	[[nodiscard]] static std::vector<not_null<UserData*>> PagesOnScreen();

	[[nodiscard]] not_null<HistoryView::Element*> view() const;
	[[nodiscard]] not_null<HistoryItem*> item() const;
	[[nodiscard]] bool matches(
		const QByteArray &html,
		const MessageContext &context) const;
	[[nodiscard]] State state() const;
	[[nodiscard]] bool heavy() const;
	[[nodiscard]] bool stopped() const;
	[[nodiscard]] std::optional<int> height() const;
	[[nodiscard]] RendererCore *core() const;
	[[nodiscard]] RendererCore *interactive() const;
	[[nodiscard]] std::optional<HeightLayout> heightLayout() const;

	void attachView(
		not_null<HistoryView::Element*> view,
		Fn<void()> resize,
		Fn<void()> repaint,
		Fn<void()> heavyChanged);
	void setSize(int width, double maxHeight);
	void setCut(Images::CornersMaskRef corners, bool autoHeight);
	void setSafeArea(ContentSafeArea area);
	void setViewportHeight(double height);
	void laidOut(int height);
	void setTheme(std::shared_ptr<const twidget::WidgetTheme> theme);
	void setWindow(not_null<QWidget*> window);
	void painted();
	void unload();
	void grantsChanged();

	[[nodiscard]] QString logText() const;
	void requestLog(Fn<void(const QString &text)> done);

private:
	struct Host;

	friend Runtime *FindRuntime(not_null<const HistoryView::Element*> view);

	enum class Demand : uchar {
		None,
		Paint,
		GatedPaint,
	};

	enum class Discard : uchar {
		Storage,
		Sibling,
		Own,
		Stale,
		Capacity,
	};

	struct Request {
		std::shared_ptr<HostedRun> run;
		Demand paint = Demand::None;
		bool recovery = false;
		bool started = false;
		bool left = false;
		bool owned = false;
	};

	struct HeldRequest {
		not_null<RendererCore*> renderer;
		std::string data;
		Fn<void(const twidget::WidgetRequestOutcome &)> respond;
	};

	template <typename Callback>
	static void EnumerateMessages(Callback &&callback);
	static void WatchSession(not_null<Main::Session*> session);
	[[nodiscard]] static std::shared_ptr<MessageMemory> RememberMessage(
		not_null<HistoryItem*> item,
		const QByteArray &html);
	[[nodiscard]] static std::shared_ptr<MessageMemory> RememberPage(
		not_null<UserData*> bot,
		const QByteArray &html);
	static void PostCheck();
	static void Check();
	static void RefreshVisibility();
	static void ScheduleStarts();
	static void Drain();
	static void Sample(const std::shared_ptr<Host> &host);
	static void SampleDone(
		const std::shared_ptr<Host> &host,
		uint64 request,
		bool last,
		QString text);
	static void ThemeDone(const std::shared_ptr<Host> &host);
	static void WalletAvailabilityChanged(not_null<Main::Session*> session);
	[[nodiscard]] static Runtime *FindVictim();
	static void TrimKept();
	static void FinishRun(
		std::shared_ptr<HostedRun> run,
		HostedDecision decision);
	static void RunGone(
		const std::shared_ptr<HostedRun> &run,
		const HostedWithdrawal &withdrawal);
	[[nodiscard]] static bool ChargeRun(HostedRun &run, MessageMemory &memory);

	[[nodiscard]] Main::Session &session() const;
	[[nodiscard]] GlobalMsgId testKey() const;
	[[nodiscard]] twidget::WidgetData hostData() const;
	[[nodiscard]] twidget::WidgetContext hostContext() const;
	[[nodiscard]] bool currentContent() const;
	[[nodiscard]] bool currentGrants() const;
	[[nodiscard]] bool crashedOut() const;
	[[nodiscard]] bool startable() const;
	[[nodiscard]] bool demanded() const;
	[[nodiscard]] bool storageRetiring() const;
	[[nodiscard]] bool wantsStart();
	[[nodiscard]] bool runsDeciding(const HostedRun *self = nullptr) const;
	[[nodiscard]] bool queryVisible() const;
	[[nodiscard]] bool displayed() const;
	[[nodiscard]] bool watchedOnScreen() const;

	void recordStop(not_null<RendererCore*> renderer);
	int breakCrashRun();
	void start();
	void release();
	void cancelStart();
	void gatePaint();
	void releaseAttempt(Discard discard, const QString &note);
	void applyFinal(const HostedRun &run);
	void stopForRun(const HostedDecision &decision);
	[[nodiscard]] bool livesWork(uint64 work) const;
	void restartSpared(uint64 work);
	void resourcesReady(
		int generation,
		std::shared_ptr<twidget::SandboxResources> resources);
	void construct(std::shared_ptr<twidget::SandboxResources> resources);
	[[nodiscard]] std::shared_ptr<HostedRun> createRun();
	void constructed(
		int generation,
		std::shared_ptr<twidget::WidgetHost> host,
		const twidget::WidgetData &data,
		const QString &error,
		uint64 storage,
		std::weak_ptr<twidget::SandboxHostedChannel> channel);
	void retire(State state, bool keepOwnDeath = false);
	[[nodiscard]] Fn<void(twidget::WidgetHost &host)> keepStill(bool ended);
	void stopForCrashes();
	void fail(const QString &error);
	void failResources();

	void subscribeLive();
	void subscribeStill();
	void coreUpdated(
		not_null<RendererCore*> renderer,
		bool repaint,
		bool client);
	void cursorChanged(not_null<RendererCore*> renderer);
	void coreStopped(not_null<RendererCore*> renderer, bool client);
	void stillUpdated(
		not_null<RendererCore*> renderer,
		bool stopped,
		bool repaint,
		bool client);
	void stillKeptChanged(not_null<RendererCore*> renderer);
	void linkRequested(
		not_null<RendererCore*> renderer,
		const std::string &url,
		bool telegram);
	void botRequested(
		not_null<RendererCore*> renderer,
		const std::string &data,
		bool wallet,
		bool background,
		const twidget::WalletCall *call,
		Fn<void(const twidget::WidgetRequestOutcome &outcome)> respond);
	void sendHeld();
	void walletCalled(
		const twidget::WalletCall &call,
		Fn<void(const twidget::WidgetRequestOutcome &outcome)> respond);
	void copyRequested(
		not_null<RendererCore*> renderer,
		const std::string &text);
	void watchChanged(not_null<RendererCore*> renderer, bool on);

	void syncHostVisibility();
	void syncHostTheme();
	void syncHostData();
	void syncPendingData();
	void syncHostSafeArea();
	void syncHostViewport();
	[[nodiscard]] RendererSize sizeRequest() const;
	void applySize();
	[[nodiscard]] int effectiveHeight() const;
	[[nodiscard]] ResizeAnchor heightAnchor() const;
	void markHeight(bool client);
	void displayChanged(bool repaint);
	void postShownDisplay();
	void emojiRefreshed();
	void heavyStateChanged(bool wasHeavy);
	void addNote(const QString &text);
	void applySample(uint64 host, uint64 request, bool last, QString text);

	HistoryView::Element *_view = nullptr;
	HistoryItem * const _item = nullptr;
	const std::unique_ptr<const RuntimePage> _page;
	const QByteArray _html;
	const MessageContext _context;
	Fn<void()> _resize;
	Fn<void()> _repaint;
	Fn<void()> _heavyChanged;
	const std::unique_ptr<Bridge> _bridge;
	const std::shared_ptr<MessageMemory> _memory;
	std::shared_ptr<Host> _host;
	std::shared_ptr<const twidget::WidgetTheme> _theme;
	std::shared_ptr<const twidget::WidgetTheme> _hostTheme;
	std::unique_ptr<RendererCore> _live;
	std::unique_ptr<RendererCore> _still;
	std::unique_ptr<RendererCut> _cut;
	std::vector<QString> _notes;
	QString _stopReason;
	QString _summary;
	Fn<void(const QString &text)> _logDone;
	QPointer<QWidget> _window;
	std::optional<HeldRequest> _held;
	rpl::lifetime _liveLifetime;
	rpl::lifetime _stillLifetime;
	rpl::lifetime _windowLifetime;
	rpl::lifetime _pageLifetime;
	std::optional<int> _shownHeight;
	const uint64 _contentSerial = 0;
	uint64 _hiddenSerial = 0;
	uint64 _keptSerial = 0;
	uint64 _queueSerial = 0;
	uint64 _lastHost = 0;
	uint64 _summaryHost = 0;
	uint64 _summaryRequest = 0;
	uint64 _logHost = 0;
	double _maxHeight = 0.;
	double _viewportHeight = 0.;
	double _hostViewportHeight = 0.;
	Request _request;
	int _generation = 0;
	int _width = 0;
	HeightLayout _layout;
	ContentSafeArea _safeArea;
	ContentSafeArea _hostSafeArea;
	State _state = State::Idle;
	bool _visible = false;
	bool _hostVisible = false;
	bool _windowKnown = false;
	bool _stopFatal = false;
	bool _summaryLast = false;
	bool _displayDeferred = false;
	bool _displayPosted = false;
	bool _clientPending = false;
	bool _stillKept = false;
	bool _dataPending = false;

};

[[nodiscard]] double CssFromLogical(int logical);
[[nodiscard]] int LogicalHeight(double css);
[[nodiscard]] int PageLogicalHeight(double css);
[[nodiscard]] int LogicalWidth(double css);

[[nodiscard]] MessageContext PageContext(
	not_null<UserData*> bot,
	bool canQuery,
	bool backgroundQuery);

[[nodiscard]] QString ClipLogLine(QString text, int length = kMaxLogLine);
[[nodiscard]] QString ClipLogLine(const std::string &text);

[[nodiscard]] Runtime *FindRuntime(
	not_null<const HistoryView::Element*> view);

} // namespace Tgw
