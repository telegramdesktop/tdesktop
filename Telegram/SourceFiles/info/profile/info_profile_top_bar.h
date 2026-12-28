/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/object_ptr.h"
#include "data/data_boosts.h"
#include "info/profile/tabs/info_profile_tab_top_bar_bindings.h"
#include "info/profile/info_profile_badge.h"
#include "info/info_controller.h" // Key
#include "ui/controls/swipe_handler_data.h"
#include "ui/effects/animations.h"
#include "ui/rp_widget.h"
#include "ui/userpic_view.h"

namespace Api {
class Boosts;
} // namespace Api

namespace Data {
class ForumTopic;
class DocumentMedia;
struct SavedStarGift;
struct ColorProfileSet;
class SavedStarGiftId;
} // namespace Data

namespace Info::Profile {
class TopicIconView;
} // namespace Info::Profile

namespace Lottie {
class Animation;
class MultiPlayer;
} // namespace Lottie

namespace Ui {
class UploadProgressOverlay;
class UserpicTransition;
class VideoUserpicPlayer;
struct OutlineSegment;
namespace Text {
class CustomEmoji;
} // namespace Text
} // namespace Ui

class PeerData;

namespace base {
class Timer;
} // namespace base

namespace style {
struct InfoTopBar;
struct InfoPeerBadge;
struct FlatLabel;
} //namespace style

namespace Ui {
class AnimatedString;
class FlatLabel;
class GlareTooltip;
class IconButton;
class InputField;
class LabelWithNumbers;
class MarqueeLabel;
class PopupMenu;
class RoundButton;
class StarsRating;
template <typename Widget>
class FadeWrap;
class HorizontalFitContainer;
namespace Animations {
class Simple;
} // namespace Animations
} //namespace Ui

namespace Info {
class Controller;
class Key;
enum class Wrap;
} //namespace Info

namespace Ui::Menu {
struct MenuCallback;
} //namespace Ui::Menu

namespace Info::Profile {

class Badge;
class PillsRow;
class StatusLabel;
class TopBarActionButton;

struct TopBarActionButtonStyle;

enum class TopBarAction : quint64 {
	AddStory = (1 << 0),
};

[[nodiscard]] bool TopBarActionHidden(TopBarAction action);
void SetTopBarActionHidden(TopBarAction action, bool hidden);

class TopBar final : public Ui::RpWidget {
public:
	enum class Source {
		Profile,
		Stories,
		Preview,
		Community,
	};

	struct Descriptor {
		not_null<Window::SessionController*> controller;
		Key key;
		rpl::producer<Wrap> wrap;
		Source source = Source::Profile;
		PeerData *peer = nullptr;
		rpl::producer<bool> backToggles;
		rpl::producer<> showFinished;
		rpl::producer<TextWithEntities> customStatus;
		Fn<void()> showSavedMusic;
	};

	struct AnimatedPatternPoint {
		QPointF basePosition;
		float64 size = 0.;
		float64 startTime = 0.;
		float64 endTime = 0.;
	};

	TopBar(not_null<Ui::RpWidget*> parent, Descriptor descriptor);
	~TopBar();

	[[nodiscard]] rpl::producer<> backRequest() const;

	void setOnlineCount(rpl::producer<int> &&count);
	void bindActiveTab(
		rpl::producer<TabTopBarBindings> bindings,
		rpl::producer<bool> docked);
	void setupStandaloneGroupControl(
		rpl::producer<bool> state,
		rpl::producer<bool> available,
		rpl::producer<bool> reached,
		Fn<void(bool)> toggle);

	void checkBeforeCloseByEscape(Fn<void()> close);
	[[nodiscard]] bool searchAvailable() const;
	void showSearch();

	void setRoundEdges(bool value);
	void setLottieSingleLoop(bool value);
	void setColorProfileIndex(std::optional<uint8> index);
	void setPatternEmojiId(std::optional<DocumentId> patternEmojiId);
	void setLocalEmojiStatusId(EmojiStatusId emojiStatusId);

	rpl::producer<int> desiredHeightValue() const override;

protected:
	void resizeEvent(QResizeEvent *e) override;
	void paintEvent(QPaintEvent *e) override;

private:
	[[nodiscard]] bool clipTouchesRoundedCorners(const QRect &clip) const;
	void paintEdges(
		QPainter &p,
		const QRect &clip,
		const QBrush &brush) const;
	void paintEdges(QPainter &p, const QRect &clip) const;
	void updateLabelsPosition();
	[[nodiscard]] float64 progressForHeight(int height) const;
	[[nodiscard]] int titleMostLeft() const;
	[[nodiscard]] int statusMostLeft() const;
	[[nodiscard]] QRect userpicGeometry() const;
	void updateGiftButtonsGeometry(
		float64 progressCurrent,
		const QRect &userpicRect);
	void paintUserpic(QPainter &p, const QRect &geometry);
	void updateVideoUserpic();
	void showTopBarMenu(
		not_null<Window::SessionController*> controller,
		bool check);
	void fillTopBarMenu(
		not_null<Window::SessionController*> controller,
		const Ui::Menu::MenuCallback &addAction);
	Fn<void()> setupUserpicButton(
		not_null<Window::SessionController*> controller);
	void setupBirthdayEffect();
	void startUploadOverlay();
	void setupActions(not_null<Window::SessionController*> controller);
	void setupMyProfileActions(
		not_null<Window::SessionController*> controller,
		Fn<void()> choosePhoto);
	void setupPills(
		not_null<Window::SessionController*> controller,
		Fn<void()> showSavedMusic);
	void applyPillsReserve(int reserve);
	void openBoostsSectionForStory(
		not_null<Window::SessionController*> controller);
	void setupStoryDrop(
		not_null<TopBarActionButton*> button,
		not_null<Window::SessionController*> controller);
	void searchInCommunity(not_null<Window::SessionController*> controller);
	void finalizeActions(
		const std::vector<not_null<TopBarActionButton*>> &buttons);
	void setupButtons(
		not_null<Window::SessionController*> controller,
		Source source);
	void setupSwipeBack(not_null<Window::SessionController*> controller);
	void setupShowLastSeen(not_null<Window::SessionController*> controller);
	void setupUniqueBadgeTooltip();
	void hideBadgeTooltip();
	void setupAnimatedPattern(const QRect &userpicGeometry = QRect());
	void paintAnimatedPattern(
		QPainter &p,
		const QRect &clip,
		const QRect &userpicGeometry);
	void setupPinnedToTopGifts(
		not_null<Window::SessionController*> controller);
	void setupNewGifts(
		not_null<Window::SessionController*> controller,
		const std::vector<Data::SavedStarGift> &gifts);
	void paintPinnedToTopGifts(
		QPainter &p,
		const QRect &clip,
		const QRect &userpicGeometry);
	[[nodiscard]] QPointF calculateGiftPosition(
		int position,
		float64 progress,
		const QRect &userpicRect) const;
	void adjustColors(const std::optional<QColor> &edgeColor);
	void updateCollectibleStatus();
	void setupStoryOutline(const QRect &geometry = QRect());
	void updateStoryOutline(std::optional<QColor> edgeColor);
	void paintStoryOutline(QPainter &p, const QRect &geometry);
	void updateTitlePosition(float64 progressCurrent);
	void updateStatusPosition(float64 progressCurrent);
	void applyTabBindings(TabTopBarBindings &&bindings);
	void updateTabSwapVisibility();
	void applyTabSwapProgress(float64 progress);
	void refreshTabSubtitle();
	void paintTabSubtitle(QPainter &p);
	void updateRightButtonsPosition();
	void updateTabGroupActive();
	[[nodiscard]] bool tabSwapActive() const;
	void setTabSelectedItems(SelectedItems &&items);
	void createTabSelectionBar();
	void updateTabSelectionState();
	void updateTabSelectionGeometry();
	void raiseTabSelectionOverlay();
	[[nodiscard]] bool tabSelectionMode() const;
	void showTabSearch();
	void hideTabSearch();
	bool cancelTabSearch();
	void raiseTabSearchOverlay();
	void updateTabSearchGeometry();
	[[nodiscard]] int calculateRightButtonsWidth() const;
	[[nodiscard]] const style::FlatLabel &statusStyle() const;
	void setupStatusWithRating();
	void bindStatus();
	[[nodiscard]] TopBarActionButtonStyle mapActionStyle(
		std::optional<QColor> c) const;
	[[nodiscard]] std::optional<QColor> buttonsColorOverride() const;
	void updateButtonsColorOverride();

	[[nodiscard]] rpl::producer<QString> nameValue() const;

	[[nodiscard]] auto effectiveColorProfile()
	const -> std::optional<Data::ColorProfileSet>;
	[[nodiscard]] auto effectiveCollectible()
	const -> std::shared_ptr<Data::EmojiStatusCollectible>;

	const not_null<PeerData*> _peer;
	const not_null<PeerData*> _profilePeer;
	Data::ForumTopic *_topic = nullptr;
	const Key _key;
	rpl::variable<Wrap> _wrap;
	const style::InfoTopBar &_st;
	const Source _source;
	const bool _savedMessages = false;

	std::unique_ptr<base::Timer> _badgeTooltipHide;
	const std::unique_ptr<Badge> _botVerify;
	rpl::variable<Badge::Content> _badgeContent;
	const Fn<bool()> _gifPausedChecker;
	const std::unique_ptr<Badge> _badge;
	const std::unique_ptr<Badge> _verified;

	const bool _hasActions;
	const int _minForProgress;
	std::unique_ptr<PillsRow> _pills;
	rpl::variable<int> _pillsReserve = 0;

	std::unique_ptr<Ui::GlareTooltip> _badgeTooltip;
	std::vector<std::unique_ptr<Ui::GlareTooltip>> _badgeOldTooltips;
	uint64 _badgeCollectibleId = 0;

	object_ptr<Ui::MarqueeLabel> _title;
	std::unique_ptr<Ui::StarsRating> _starsRating;
	std::unique_ptr<Ui::AnimatedString> _tabSubtitle;
	QString _tabSubtitleText;
	std::optional<QColor> _tabSubtitleOverride;
	bool _tabBindingsActive = false;
	bool _tabSwapShown = false;
	Ui::Animations::Simple _tabSwapAnimation;
	rpl::variable<bool> _tabsDocked = false;
	rpl::lifetime _tabBindingsLifetime;

	object_ptr<Ui::FadeWrap<Ui::RpWidget>> _tabSelectionBar = { nullptr };
	Ui::IconButton *_tabSelectionCancel = nullptr;
	Ui::LabelWithNumbers *_tabSelectionText = nullptr;
	Ui::IconButton *_tabSelectionForward = nullptr;
	Ui::IconButton *_tabSelectionDelete = nullptr;
	Ui::IconButton *_tabSelectionStoryInProfile = nullptr;
	Ui::IconButton *_tabSelectionStoryPin = nullptr;
	SelectedItems _tabSelectedItems;
	Fn<void(SelectionAction)> _tabSelectionAction;
	Fn<void(const Ui::Menu::MenuCallback&)> _tabFillMenu;

	object_ptr<Ui::FadeWrap<Ui::RpWidget>> _tabSearchBar = { nullptr };
	Ui::InputField *_tabSearchField = nullptr;
	bool _tabSearchAvailable = false;
	bool _tabSearchShown = false;
	Fn<void(QString)> _tabApplySearch;
	Fn<void(bool)> _tabSetGroup;
	bool _tabGroupActive = false;
	bool _tabGroupAvailable = false;
	bool _standaloneGroup = false;
	bool _standaloneGroupReached = false;
	object_ptr<Ui::FlatLabel> _status;
	std::unique_ptr<StatusLabel> _statusLabel;
	rpl::variable<int> _statusShift = 0;
	rpl::producer<TextWithEntities> _customStatus;
	object_ptr<Ui::FadeWrap<Ui::RoundButton>> _showLastSeen = { nullptr };
	object_ptr<Ui::RoundButton> _forumButton = { nullptr };

	std::shared_ptr<style::FlatLabel> _statusSt;
	std::shared_ptr<style::InfoPeerBadge> _botVerifySt;
	std::shared_ptr<style::InfoPeerBadge> _badgeSt;
	std::shared_ptr<style::InfoPeerBadge> _verifiedSt;

	rpl::variable<float64> _progress = 0.;
	bool _roundEdges = true;

	rpl::variable<std::optional<QColor>> _edgeColor;
	bool _hasGradientBg = false;
	std::optional<QColor> _solidBg;
	QImage _cachedGradient;
	QPainterPath _cachedClipPath;
	std::unique_ptr<Ui::Text::CustomEmoji> _patternEmoji;
	QImage _basePatternImage;

	std::vector<AnimatedPatternPoint> _animatedPoints;
	QRect _lastUserpicRect;

	base::unique_qptr<Ui::AbstractButton> _userpicButton;
	Fn<void()> _refreshUserpicInteraction;
	FullMsgId _previousChatPhoto;

	Ui::PeerUserpicView _userpicView;
	InMemoryKey _userpicUniqueKey;
	QImage _cachedUserpic;
	std::unique_ptr<Ui::UserpicTransition> _userpicTransition;
	Ui::Animations::Simple _userpicAnimation;
	Ui::CommunityUserpicEffect _communityUserpicEffect;
	bool _communityEffect = false;
	std::unique_ptr<Ui::VideoUserpicPlayer> _videoUserpicPlayer;
	std::unique_ptr<TopicIconView> _topicIconView;
	std::unique_ptr<Ui::UploadProgressOverlay> _uploadOverlay;
	rpl::lifetime _uploadLifetime;
	uint64 _photoGeneration = 0;
	bool _hasUserpicFrame = false;
	std::unique_ptr<base::Timer> _userpicRemoval;
	rpl::lifetime _userpicLoadingLifetime;

	base::unique_qptr<Ui::IconButton> _close;
	base::unique_qptr<Ui::FadeWrap<Ui::IconButton>> _back;
	rpl::variable<bool> _backToggles;

	rpl::event_stream<> _backClicks;
	Ui::Controls::SwipeBackResult _swipeBackData;

	base::unique_qptr<Ui::FadeWrap<Ui::IconButton>> _tabMenuToggle;
	base::unique_qptr<Ui::FadeWrap<Ui::IconButton>> _tabSearchToggle;
	base::unique_qptr<Ui::FadeWrap<Ui::IconButton>> _tabGroupToggle;
	base::unique_qptr<Ui::PopupMenu> _peerMenu;
	base::unique_qptr<Ui::PopupMenu> _actionContextMenu;

	Ui::RpWidget *_actionMore = nullptr;

	base::unique_qptr<Ui::HorizontalFitContainer> _actions;
	base::unique_qptr<Ui::RpWidget> _actionsShadow;

	std::unique_ptr<Lottie::MultiPlayer> _lottiePlayer;
	bool _lottieSingleLoop = false;
	struct PinnedToTopGiftEntry {
		Data::SavedStarGiftId manageId;
		// QString slug;
		Lottie::Animation *animation = nullptr;
		std::shared_ptr<Data::DocumentMedia> media;
		QImage bg;
		QImage lastFrame;
		int position = 0;
		base::unique_qptr<Ui::AbstractButton> button;
	};
	bool _pinnedToTopGiftsFirstTimeShowed = false;
	std::vector<PinnedToTopGiftEntry> _pinnedToTopGifts;
	std::unique_ptr<Ui::Animations::Simple> _giftsAppearing;
	std::unique_ptr<Ui::Animations::Simple> _giftsHiding;
	rpl::lifetime _giftsLoadingLifetime;

	QBrush _storyOutlineBrush;
	std::vector<Ui::OutlineSegment> _storySegments;
	bool _hasStories = false;
	bool _hasLiveStories = false;
	Api::Boosts *_boostsApi = nullptr;
	std::optional<Data::BoostStatus> _boostsStatus;
	rpl::variable<bool> _storyBoostsLoading = false;

	std::optional<uint8> _localColorProfileIndex;
	std::optional<DocumentId> _localPatternEmojiId;
	std::shared_ptr<Data::EmojiStatusCollectible> _localCollectible;

};

} // namespace Info::Profile
