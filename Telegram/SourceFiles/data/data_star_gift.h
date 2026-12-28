/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Main {
class Session;
} // namespace Main

namespace Ui {
struct ColorCollectible;
} // namespace Ui

namespace Data {

enum class UniqueGiftRarity : int {
	Default = 0,
	Uncommon = -1,
	Rare = -2,
	Epic = -3,
	Legendary = -4,
};

struct UniqueGiftAttribute {
	QString name;
	int rarityValue = 0;

	[[nodiscard]] UniqueGiftRarity rarityType() const {
		return (rarityValue >= 0)
			? UniqueGiftRarity::Default
			: UniqueGiftRarity(rarityValue);
	}
	[[nodiscard]] int rarityPermille() const {
		return (rarityValue >= 0) ? rarityValue : 0;
	}

	friend inline bool operator==(
		const UniqueGiftAttribute &,
		const UniqueGiftAttribute &) = default;
};

struct UniqueGiftRarityColors {
	QColor bg;
	QColor fg;
};

[[nodiscard]] QString UniqueGiftRarityText(UniqueGiftRarity type);
[[nodiscard]] UniqueGiftRarityColors UniqueGiftRarityBadgeColors(
	UniqueGiftRarity type);
[[nodiscard]] QString UniqueGiftAttributeText(
	const UniqueGiftAttribute &attribute);
[[nodiscard]] bool UniqueGiftAttributeHasSpecialRarity(
	const UniqueGiftAttribute &attribute);

struct UniqueGiftModel : UniqueGiftAttribute {
	not_null<DocumentData*> document;

	friend inline bool operator==(
		const UniqueGiftModel &,
		const UniqueGiftModel &) = default;
};

struct UniqueGiftPattern : UniqueGiftAttribute {
	not_null<DocumentData*> document;

	friend inline bool operator==(
		const UniqueGiftPattern &,
		const UniqueGiftPattern &) = default;
};

struct UniqueGiftBackdrop : UniqueGiftAttribute {
	QColor centerColor;
	QColor edgeColor;
	QColor patternColor;
	QColor textColor;
	int id = 0;

	friend inline bool operator==(
		const UniqueGiftBackdrop &,
		const UniqueGiftBackdrop &) = default;
};

struct UniqueGiftAttributes {
	std::vector<UniqueGiftModel> models;
	std::vector<UniqueGiftBackdrop> backdrops;
	std::vector<UniqueGiftPattern> patterns;
};

struct UniqueGiftOriginalDetails {
	PeerId senderId = 0;
	PeerId recipientId = 0;
	TimeId date = 0;
	TextWithEntities message;
};

struct UniqueGiftValue {
	QString currency;
	int64 valuePrice = 0;
	int64 valuePriceUsd = 0;
	int64 valueWeekAgoUsd = 0;
	CreditsAmount initialPriceStars;
	int64 initialSalePrice = 0;
	TimeId initialSaleDate = 0;
	int64 lastSalePrice = 0;
	TimeId lastSaleDate = 0;
	int64 averagePrice = 0;
	int64 minimumPrice = 0;
	int forSaleOnTelegram = 0;
	int forSaleOnFragment = 0;
	QString fragmentUrl;
	bool lastSaleFragment = false;
};

struct UniqueGift {
	CollectibleId id = 0;
	uint64 initialGiftId = 0;
	QString slug;
	QString title;
	QString giftAddress;
	QString ownerAddress;
	QString ownerName;
	PeerId ownerId = 0;
	PeerId hostId = 0;
	PeerData *releasedBy = nullptr;
	PeerData *themeUser = nullptr;
	int64 nanoTonForResale = -1;
	int64 nanoTonMinOffer = 0;
	int craftChancePermille = 0;
	int starsForResale = -1;
	int starsForTransfer = -1;
	int starsMinOffer = -1;
	std::optional<int> feeBps;
	int number = 0;
	bool onlyAcceptTon = false;
	bool canBeTheme = false;
	bool crafted = false;
	bool burned = false;
	bool onchainSale = false;
	bool fixedSale = false;
	bool mySale = false;
	TimeId exportAt = 0;
	TimeId canTransferAt = 0;
	TimeId canResellAt = 0;
	TimeId canCraftAt = 0;
	UniqueGiftModel model;
	UniqueGiftPattern pattern;
	UniqueGiftBackdrop backdrop;
	UniqueGiftOriginalDetails originalDetails;
	std::shared_ptr<UniqueGiftValue> value;
	std::shared_ptr<Ui::ColorCollectible> peerColor;
};

[[nodiscard]] QString UniqueGiftName(const UniqueGift &gift);
[[nodiscard]] QString UniqueGiftName(const QString &title, int number);

[[nodiscard]] bool UniqueGiftOnSale(const UniqueGift &gift);
[[nodiscard]] bool UniqueGiftOnchainPurchase(const UniqueGift &gift);

[[nodiscard]] CreditsAmount UniqueGiftResaleStars(const UniqueGift &gift);
[[nodiscard]] CreditsAmount UniqueGiftResaleTon(const UniqueGift &gift);
[[nodiscard]] CreditsAmount UniqueGiftResaleAsked(const UniqueGift &gift);
[[nodiscard]] bool UniqueGiftResaleBuyTon(
	const UniqueGift &gift,
	bool preferTon);

[[nodiscard]] std::optional<int64> PriceAfterSaleFee(
	int64 price,
	std::optional<int> feeBps);

[[nodiscard]] int64 GiftDisplayNanos(int64 nanos);
[[nodiscard]] QString FormatGiftGramAmount(int64 nanos);
[[nodiscard]] QString FormatGiftGramAmountWithUnit(int64 nanos);
[[nodiscard]] TextWithEntities FormatGiftResaleStars(const UniqueGift &gift);
[[nodiscard]] TextWithEntities FormatGiftResaleTon(int64 nanos);
[[nodiscard]] TextWithEntities FormatGiftResaleTon(const UniqueGift &gift);
[[nodiscard]] TextWithEntities FormatGiftResaleAsked(const UniqueGift &gift);

struct StarGiftBackground {
	QColor center;
	QColor edge;
	QColor text;

	[[nodiscard]] UniqueGiftBackdrop backdrop() const {
		return {
			.centerColor = center,
			.edgeColor = edge,
			.patternColor = edge,
			.textColor = text,
		};
	}
};

struct StarGift {
	uint64 id = 0;
	std::shared_ptr<UniqueGift> unique;
	std::shared_ptr<StarGiftBackground> background;
	int64 stars = 0;
	int64 starsConverted = 0;
	int64 starsToUpgrade = 0;
	int64 starsResellMin = 0;
	not_null<DocumentData*> document;
	PeerData *releasedBy = nullptr;
	QString resellTitle;
	int resellCount = 0;
	QString auctionSlug;
	int auctionGiftsPerRound = 0;
	TimeId auctionStartDate = 0;
	int limitedLeft = 0;
	int limitedCount = 0;
	int perUserTotal = 0;
	int perUserRemains = 0;
	int upgradeVariants = 0;
	TimeId firstSaleDate = 0;
	TimeId lastSaleDate = 0;
	TimeId lockedUntilDate = 0;
	bool resellTonOnly : 1 = false;
	bool requirePremium : 1 = false;
	bool peerColorAvailable : 1 = false;
	bool upgradable : 1 = false;
	bool birthday : 1 = false;
	bool soldOut : 1 = false;
	bool isNew : 1 = false;

	[[nodiscard]] bool auction() const {
		return !auctionSlug.isEmpty();
	}

	friend inline bool operator==(
		const StarGift &,
		const StarGift &) = default;
};

[[nodiscard]] bool SameServedStarGift(const StarGift &a, const StarGift &b);

class SavedStarGiftId {
public:
	[[nodiscard]] static SavedStarGiftId User(MsgId messageId) {
		auto result = SavedStarGiftId();
		result.entityId = uint64(messageId.bare);
		return result;
	}
	[[nodiscard]] static SavedStarGiftId Chat(
			not_null<PeerData*> peer,
			uint64 savedId) {
		auto result = SavedStarGiftId();
		result.peer = peer;
		result.entityId = savedId;
		return result;
	}

	[[nodiscard]] bool isUser() const {
		return !peer;
	}
	[[nodiscard]] bool isChat() const {
		return peer != nullptr;
	}

	[[nodiscard]] MsgId userMessageId() const {
		return peer ? MsgId(0) : MsgId(entityId);
	}
	[[nodiscard]] PeerData *chat() const {
		return peer;
	}
	[[nodiscard]] uint64 chatSavedId() const {
		return peer ? entityId : 0;
	}

	explicit operator bool() const {
		return entityId != 0;
	}

	friend inline bool operator==(
		const SavedStarGiftId &,
		const SavedStarGiftId &) = default;
	friend inline auto operator<=>(
		const SavedStarGiftId &,
		const SavedStarGiftId &) = default;

private:
	PeerData *peer = nullptr;
	uint64 entityId = 0;

};

struct SavedStarGift {
	StarGift info;
	SavedStarGiftId manageId;
	std::vector<int> collectionIds;
	TextWithEntities message;
	int64 starsConverted = 0;
	int64 starsUpgradedBySender = 0;
	int64 starsForDetailsRemove = 0;
	QString giftPrepayUpgradeHash;
	PeerId fromId = 0;
	TimeId date = 0;
	int giftNum = 0;
	bool upgradeSeparate = false;
	bool upgradable = false;
	bool anonymous = false;
	bool pinned = false;
	bool hidden = false;
	bool mine = false;
	bool refunded = false;
};

struct GiftUpgradeSpinner {
	enum class State {
		Initial, // Didn't start the upgrade.
		Preparing, // Upgraded, requested Cover to prepare the spinners.
		Loading, // Cover started preparing the spinners.
		Prepared, // Cover prepared the spinners, waiting for nextToUpgrade.
		Started, // Started spinning animations.
		FinishBackdrop, // Ready to animate to target backdrop.
		FinishedBackdrop, // Backdrop finishes spinning.
		FinishPattern, // Ready to animate to target pattern.
		FinishedPattern, // Pattern finishes spinning.
		FinishModel, // Ready to animate to target model.
		FinishedModel, // All spinners finish animating or user pressed Skip.
		Finished, // Animations finished, show fireworks.
		Timeout, // Waited for Prepared for too long, skipping animations.
	};

	Data::UniqueGiftAttributes attributes;
	std::shared_ptr<Data::UniqueGift> target;
	rpl::variable<State> state;
};

struct GiftUpgradeResult {
	StarGift info;
	SavedStarGiftId manageId;
	TimeId date = 0;
	int starsForDetailsRemove = 0;
	bool saved = false;
};

struct GiftCollection {
	int id = 0;
	int count = 0;
	QString title;
	DocumentData *icon = nullptr;
	uint64 hash = 0;
};

struct UniqueGiftModelCount {
	UniqueGiftModel model;
	int count = 0;
	bool crafted = false;
};

struct UniqueGiftBackdropCount {
	UniqueGiftBackdrop backdrop;
	int count = 0;
};

struct UniqueGiftPatternCount {
	UniqueGiftPattern pattern;
	int count = 0;
};

enum class ResaleGiftsSort {
	Date,
	Price,
	Number,
	PriceDescending,
};

enum class GiftAttributeIdType {
	Model,
	Pattern,
	Backdrop,
};

struct GiftAttributeId {
	uint64 value = 0;
	GiftAttributeIdType type = GiftAttributeIdType::Model;

	friend inline auto operator<=>(
		GiftAttributeId,
		GiftAttributeId) = default;
	friend inline bool operator==(
		GiftAttributeId,
		GiftAttributeId) = default;
};

[[nodiscard]] GiftAttributeId IdFor(const UniqueGiftBackdrop &value);
[[nodiscard]] GiftAttributeId IdFor(const UniqueGiftModel &value);
[[nodiscard]] GiftAttributeId IdFor(const UniqueGiftPattern &value);

struct MyGiftsDescriptor {
	std::vector<SavedStarGift> list;
	QString offset;
};

enum class MyUniqueType {
	OwnedAndHosted,
	OnlyOwned,
};

[[nodiscard]] rpl::producer<MyGiftsDescriptor> PeerUniqueGiftsSlice(
	not_null<PeerData*> peer,
	MyUniqueType type,
	QString offset = QString());
[[nodiscard]] rpl::producer<MyGiftsDescriptor> MyUniqueGiftsSlice(
	not_null<Main::Session*> session,
	MyUniqueType type,
	QString offset = QString());

struct ResaleGiftsAttributes {
	std::vector<UniqueGiftModelCount> models;
	std::vector<UniqueGiftBackdropCount> backdrops;
	std::vector<UniqueGiftPatternCount> patterns;
	uint64 hash = 0;
};

struct ResaleGiftsDescriptor {
	uint64 giftId = 0;
	QString title;
	QString offset;
	std::vector<StarGift> list;
	std::vector<UniqueGiftModelCount> models;
	std::vector<UniqueGiftBackdropCount> backdrops;
	std::vector<UniqueGiftPatternCount> patterns;
	int count = 0;
	int unlistedCount = 0;
	ResaleGiftsSort sort = ResaleGiftsSort::Date;
};

struct ResaleGiftsFilter {
	base::flat_set<GiftAttributeId> attributes;
	QString query;
	std::vector<uint64> giftIds;
	ResaleGiftsSort sort = ResaleGiftsSort::Price;
	bool forCraft = false;
	bool starsOnly = false;
	bool tonOnly = false;
	bool fragmentOnly = false;

	friend inline bool operator==(
		const ResaleGiftsFilter &,
		const ResaleGiftsFilter &) = default;
};

struct UnlistedGiftsFilter {
	std::vector<uint64> giftIds;
	base::flat_set<GiftAttributeId> attributes;
	int number = 0;

	friend inline bool operator==(
		const UnlistedGiftsFilter &,
		const UnlistedGiftsFilter &) = default;
};

[[nodiscard]] rpl::producer<ResaleGiftsDescriptor> ResaleGiftsSlice(
	not_null<Main::Session*> session,
	uint64 giftId,
	ResaleGiftsFilter filter = {},
	QString offset = QString());

struct CraftGiftsDescriptor {
	uint64 giftId = 0;
	QString offset;
	std::vector<SavedStarGift> list;
	int count = 0;
};

[[nodiscard]] rpl::producer<CraftGiftsDescriptor> CraftGiftsSlice(
	not_null<Main::Session*> session,
	uint64 giftId,
	QString offset = QString());

} // namespace Data
