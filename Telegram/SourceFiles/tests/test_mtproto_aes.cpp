/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "mtproto/mtproto_auth_key.h"
#include "storage/storage_encryption.h"
#include "tests/test_named_checks.hpp"

#include <openssl/aes.h>
#include <openssl/modes.h>

#include <algorithm>
#include <numeric>
#include <random>

namespace {

using MTP::CTRState;
using Test::NamedChecks::Check;
using Test::NamedChecks::FirstFailure;

using Bytes = std::vector<uchar>;

constexpr auto kBlock = 16;
constexpr auto kKeySize = 32;
constexpr auto kIgeIvSize = 32;

constexpr auto kChunkBlocks = 64;

[[nodiscard]] Bytes Generate(int size, uint32 seed) {
	auto generator = std::mt19937(seed);
	auto result = Bytes(size);
	for (auto &byte : result) {
		byte = uchar(generator() & 0xFF);
	}
	return result;
}

[[nodiscard]] int FirstDifference(const Bytes &a, const Bytes &b) {
	const auto size = int(std::min(a.size(), b.size()));
	for (auto i = 0; i != size; ++i) {
		if (a[i] != b[i]) {
			return i;
		}
	}
	return size;
}

[[nodiscard]] std::vector<int> ChunkBoundarySizes() {
	auto result = std::vector<int>();
	for (const auto chunks : { 1, 2, 4 }) {
		for (const auto delta : { -1, 0, 1 }) {
			result.push_back((chunks * kChunkBlocks + delta) * kBlock);
		}
	}
	return result;
}

[[nodiscard]] std::vector<int> EverySize(int maxBlocks) {
	auto result = std::vector<int>();
	for (auto blocks = 1; blocks <= maxBlocks; ++blocks) {
		result.push_back(blocks * kBlock);
	}
	return result;
}

struct IgeVector {
	Bytes key;
	Bytes iv;
	Bytes plain;
};

[[nodiscard]] IgeVector MakeIgeVector(int size, uint32 seed) {
	return {
		.key = Generate(kKeySize, seed * 4 + 1),
		.iv = Generate(kIgeIvSize, seed * 4 + 2),
		.plain = Generate(size, seed * 4 + 3),
	};
}

[[nodiscard]] Bytes ReferenceIgeEncrypt(const IgeVector &vector) {
	auto iv = vector.iv;
	auto key = AES_KEY();
	AES_set_encrypt_key(vector.key.data(), 256, &key);
	auto result = Bytes(vector.plain.size());
	AES_ige_encrypt(
		vector.plain.data(),
		result.data(),
		vector.plain.size(),
		&key,
		iv.data(),
		AES_ENCRYPT);
	return result;
}

[[nodiscard]] QString CheckIge(int size, bool inPlace) {
	const auto vector = MakeIgeVector(size, uint32(size) * 2 + (inPlace ? 1 : 0));
	const auto expected = ReferenceIgeEncrypt(vector);
	const auto key = vector.key;
	const auto iv = vector.iv;
	auto input = vector.plain;
	auto separate = Bytes(inPlace ? 0 : size, uchar(0xA5));
	auto &output = inPlace ? input : separate;
	MTP::aesIgeEncryptRaw(
		input.data(),
		output.data(),
		size,
		key.data(),
		iv.data());
	const auto prefix = u"size=%1: "_q.arg(size);
	if (output != expected) {
		return prefix + u"ciphertext differs at byte %1"_q.arg(
			FirstDifference(output, expected));
	} else if (iv != vector.iv) {
		return prefix + u"caller iv changed"_q;
	} else if (key != vector.key) {
		return prefix + u"caller key changed"_q;
	} else if (!inPlace && input != vector.plain) {
		return prefix + u"input changed"_q;
	}
	auto decrypted = Bytes(size);
	MTP::aesIgeDecryptRaw(
		output.data(),
		decrypted.data(),
		size,
		key.data(),
		iv.data());
	if (decrypted != vector.plain) {
		return prefix + u"aesIgeDecryptRaw differs at byte %1"_q.arg(
			FirstDifference(decrypted, vector.plain));
	}
	return QString();
}

[[nodiscard]] QString CheckIgeSizes(
		const std::vector<int> &sizes,
		bool inPlace) {
	for (const auto size : sizes) {
		const auto failure = CheckIge(size, inPlace);
		if (!failure.isEmpty()) {
			return failure;
		}
	}
	return QString();
}

[[nodiscard]] QString CheckIgeContinuation(int first, int second) {
	const auto size = first + second;
	const auto vector = MakeIgeVector(size, 0x1CE + uint32(first));
	auto whole = Bytes(size);
	MTP::aesIgeEncryptRaw(
		vector.plain.data(),
		whole.data(),
		size,
		vector.key.data(),
		vector.iv.data());
	auto parts = Bytes(size);
	MTP::aesIgeEncryptRaw(
		vector.plain.data(),
		parts.data(),
		first,
		vector.key.data(),
		vector.iv.data());
	auto iv = Bytes(kIgeIvSize);
	std::copy_n(parts.data() + first - kBlock, kBlock, iv.data());
	std::copy_n(vector.plain.data() + first - kBlock, kBlock, iv.data() + kBlock);
	MTP::aesIgeEncryptRaw(
		vector.plain.data() + first,
		parts.data() + first,
		second,
		vector.key.data(),
		iv.data());
	const auto prefix = u"split=%1+%2: "_q.arg(first).arg(second);
	const auto expected = ReferenceIgeEncrypt(vector);
	if (whole != expected) {
		return prefix + u"one call differs at byte %1"_q.arg(
			FirstDifference(whole, expected));
	} else if (parts != expected) {
		return prefix + u"two calls differ at byte %1"_q.arg(
			FirstDifference(parts, expected));
	}
	return QString();
}

[[nodiscard]] Bytes ReferenceIgeDecrypt(
		const Bytes &key,
		const Bytes &iv,
		const Bytes &encrypted) {
	auto ivCopy = iv;
	auto aes = AES_KEY();
	AES_set_decrypt_key(key.data(), 256, &aes);
	auto result = Bytes(encrypted.size());
	AES_ige_encrypt(
		encrypted.data(),
		result.data(),
		encrypted.size(),
		&aes,
		ivCopy.data(),
		AES_DECRYPT);
	return result;
}

[[nodiscard]] QString CheckIgeDecrypt(int size, bool inPlace) {
	const auto seed = 0xDEC0 + uint32(size) * 2 + (inPlace ? 1 : 0);
	const auto key = Generate(kKeySize, seed * 4 + 1);
	const auto iv = Generate(kIgeIvSize, seed * 4 + 2);
	const auto encrypted = Generate(size, seed * 4 + 3);
	const auto expected = ReferenceIgeDecrypt(key, iv, encrypted);
	auto callerKey = key;
	auto callerIv = iv;
	auto input = encrypted;
	auto separate = Bytes(inPlace ? 0 : size, uchar(0xA5));
	auto &output = inPlace ? input : separate;
	MTP::aesIgeDecryptRaw(
		input.data(),
		output.data(),
		size,
		callerKey.data(),
		callerIv.data());
	const auto prefix = u"size=%1: "_q.arg(size);
	if (output != expected) {
		const auto at = FirstDifference(output, expected);
		return prefix + u"plaintext differs at byte %1"_q.arg(at);
	} else if (callerIv != iv) {
		return prefix + u"caller iv changed"_q;
	} else if (callerKey != key) {
		return prefix + u"caller key changed"_q;
	} else if (!inPlace && input != encrypted) {
		return prefix + u"input changed"_q;
	}
	return QString();
}

[[nodiscard]] std::vector<int> DownloadMessageSizes() {
	return { 32832, 131136, 131152, 524368, 1048656 };
}

[[nodiscard]] QString CheckIgeDecryptSizes(
		const std::vector<int> &sizes,
		bool inPlace) {
	for (const auto size : sizes) {
		const auto failure = CheckIgeDecrypt(size, inPlace);
		if (!failure.isEmpty()) {
			return failure;
		}
	}
	return QString();
}

[[nodiscard]] QString CheckIgeDecryptContinuation(int first, int second) {
	const auto size = first + second;
	const auto key = Generate(kKeySize, 0xD1CE + uint32(first));
	const auto iv = Generate(kIgeIvSize, 0xD1CF + uint32(first));
	const auto encrypted = Generate(size, 0xD1D0 + uint32(first));
	const auto expected = ReferenceIgeDecrypt(key, iv, encrypted);
	auto parts = Bytes(size);
	MTP::aesIgeDecryptRaw(
		encrypted.data(),
		parts.data(),
		first,
		key.data(),
		iv.data());
	auto next = Bytes(kIgeIvSize);
	std::copy_n(encrypted.data() + first - kBlock, kBlock, next.data());
	std::copy_n(parts.data() + first - kBlock, kBlock, next.data() + kBlock);
	MTP::aesIgeDecryptRaw(
		encrypted.data() + first,
		parts.data() + first,
		second,
		key.data(),
		next.data());
	if (parts != expected) {
		return u"split=%1+%2: two calls differ at byte %3"_q
			.arg(first)
			.arg(second)
			.arg(FirstDifference(parts, expected));
	}
	return QString();
}

[[nodiscard]] Bytes RandomCounter(uint32 seed) {
	return Generate(CTRState::IvecSize, 0xC7 + seed);
}

[[nodiscard]] Bytes LowWordCarryCounter(uchar low) {
	auto result = RandomCounter(0x32);
	result[11] = 0x7E;
	result[12] = result[13] = result[14] = 0xFF;
	result[15] = low;
	return result;
}

[[nodiscard]] Bytes FullCarryCounter(uchar low) {
	auto result = Bytes(CTRState::IvecSize, uchar(0xFF));
	result.back() = low;
	return result;
}

[[nodiscard]] CTRState MakeCtrState(const Bytes &counter) {
	auto result = CTRState();
	std::copy_n(counter.data(), CTRState::IvecSize, result.ivec);
	return result;
}

void ReferenceCtrEncrypt(
		uchar *data,
		int size,
		const Bytes &key,
		CTRState &state) {
	auto aes = AES_KEY();
	AES_set_encrypt_key(key.data(), 256, &aes);
	CRYPTO_ctr128_encrypt(
		data,
		data,
		size,
		&aes,
		state.ivec,
		state.ecount,
		&state.num,
		(block128_f)AES_encrypt);
}

[[nodiscard]] QString CompareCtrState(
		const CTRState &got,
		const CTRState &expected) {
	const auto live = [](const CTRState &state) {
		return state.num
			? Bytes(std::begin(state.ecount) + state.num, std::end(state.ecount))
			: Bytes();
	};
	if (!std::equal(
			std::begin(got.ivec),
			std::end(got.ivec),
			std::begin(expected.ivec))) {
		return u"next counter differs"_q;
	} else if (got.num != expected.num) {
		return u"num=%1, expected %2"_q.arg(got.num).arg(expected.num);
	} else if (live(got) != live(expected)) {
		return u"live keystream bytes differ"_q;
	}
	return QString();
}

[[nodiscard]] QString CheckCtrCalls(
		const Bytes &counter,
		const std::vector<int> &sizes,
		uint32 seed) {
	const auto total = std::accumulate(begin(sizes), end(sizes), 0);
	const auto key = Generate(kKeySize, seed * 2 + 1);
	const auto plain = Generate(total, seed * 2 + 2);
	auto got = plain;
	auto expected = plain;
	auto gotState = MakeCtrState(counter);
	auto expectedState = gotState;
	auto offset = 0;
	for (auto i = 0; i != int(sizes.size()); ++i) {
		const auto size = sizes[i];
		MTP::aesCtrEncrypt(
			bytes::make_span(got.data() + offset, size),
			key.data(),
			&gotState);
		ReferenceCtrEncrypt(
			expected.data() + offset,
			size,
			key,
			expectedState);
		offset += size;
		const auto prefix = u"call %1 of size %2: "_q.arg(i).arg(size);
		if (got != expected) {
			return prefix + u"bytes differ at %1"_q.arg(
				FirstDifference(got, expected));
		}
		const auto state = CompareCtrState(gotState, expectedState);
		if (!state.isEmpty()) {
			return prefix + state;
		}
	}
	auto single = plain;
	auto singleState = MakeCtrState(counter);
	ReferenceCtrEncrypt(single.data(), total, key, singleState);
	if (got != single) {
		return u"split stream differs from one call at %1"_q.arg(
			FirstDifference(got, single));
	}
	const auto state = CompareCtrState(gotState, singleState);
	return state.isEmpty()
		? QString()
		: (u"split stream state against one call: "_q + state);
}

[[nodiscard]] std::vector<int> MixedSplitSizes(int total) {
	auto generator = std::mt19937(0x5917);
	auto result = std::vector<int>();
	auto left = total;
	while (left > 0) {
		const auto size = std::min(int(generator() % 5000), left);
		result.push_back(size);
		left -= size;
	}
	return result;
}

[[nodiscard]] std::vector<int> TransportStreamSizes() {
	return { 64, 131180, 73, 65628, 57, 524396, 105, 32860 };
}

constexpr auto kStorageHardwareMin = 4096;
constexpr auto kStorageChunkBlocks = 1024;

// The keystream at an offset is the tail of one stream from the start.
[[nodiscard]] Bytes ReferenceStorageCtr(
		const Bytes &key,
		const Bytes &iv,
		const Bytes &data,
		int offset) {
	auto stream = Bytes(offset, uchar(0));
	stream.insert(end(stream), begin(data), end(data));
	auto state = MakeCtrState(iv);
	ReferenceCtrEncrypt(stream.data(), int(stream.size()), key, state);
	return Bytes(begin(stream) + offset, end(stream));
}

[[nodiscard]] QString CheckStorageCtr(
		const Bytes &iv,
		int offset,
		int size,
		uint32 seed) {
	const auto key = Generate(kKeySize, seed * 2 + 1);
	const auto plain = Generate(size, seed * 2 + 2);
	const auto expected = ReferenceStorageCtr(key, iv, plain, offset);
	auto state = Storage::CtrState(
		bytes::make_span(key),
		bytes::make_span(iv));
	auto encrypted = plain;
	state.encrypt(bytes::make_span(encrypted), offset);
	const auto prefix = u"offset=%1 size=%2: "_q.arg(offset).arg(size);
	if (encrypted != expected) {
		const auto at = FirstDifference(encrypted, expected);
		return prefix + u"encrypted bytes differ at %1"_q.arg(at);
	}
	auto decrypted = encrypted;
	state.decrypt(bytes::make_span(decrypted), offset);
	if (decrypted != plain) {
		const auto at = FirstDifference(decrypted, plain);
		return prefix + u"decrypted bytes differ at %1"_q.arg(at);
	}
	auto again = plain;
	state.encrypt(bytes::make_span(again), offset);
	if (again != expected) {
		return prefix + u"second call on the same state differs"_q;
	}
	return QString();
}

[[nodiscard]] QString CheckStorageCtrSplit(
		const Bytes &iv,
		int first,
		int second,
		uint32 seed) {
	const auto key = Generate(kKeySize, seed * 2 + 1);
	const auto plain = Generate(first + second, seed * 2 + 2);
	const auto expected = ReferenceStorageCtr(key, iv, plain, 0);
	auto state = Storage::CtrState(
		bytes::make_span(key),
		bytes::make_span(iv));
	auto parts = plain;
	state.encrypt(bytes::make_span(parts).subspan(first), first);
	state.encrypt(bytes::make_span(parts).subspan(0, first), 0);
	if (parts != expected) {
		return u"split=%1+%2: bytes differ at %3"_q
			.arg(first)
			.arg(second)
			.arg(FirstDifference(parts, expected));
	}
	return QString();
}

[[nodiscard]] QString CheckStorageCtrSizes(
		const Bytes &iv,
		int offset,
		const std::vector<int> &sizes,
		uint32 seed) {
	for (const auto size : sizes) {
		const auto failure = CheckStorageCtr(iv, offset, size, seed);
		if (!failure.isEmpty()) {
			return failure;
		}
	}
	return QString();
}

[[nodiscard]] std::vector<int> StorageBoundarySizes() {
	auto result = std::vector<int>{ 0, kBlock, 2 * kBlock };
	for (const auto delta : { -kBlock, 0, kBlock }) {
		result.push_back(kStorageHardwareMin + delta);
	}
	for (const auto chunks : { 1, 2, 3 }) {
		for (const auto delta : { -1, 0, 1 }) {
			result.push_back((chunks * kStorageChunkBlocks + delta) * kBlock);
		}
	}
	return result;
}

[[nodiscard]] std::vector<Check> Checks() {
	return {
		{ "ige.block.separate", [] {
			return CheckIgeSizes({ kBlock }, false);
		} },
		{ "ige.block.in-place", [] {
			return CheckIgeSizes({ kBlock }, true);
		} },
		{ "ige.chunk-boundaries.separate", [] {
			return CheckIgeSizes(ChunkBoundarySizes(), false);
		} },
		{ "ige.chunk-boundaries.in-place", [] {
			return CheckIgeSizes(ChunkBoundarySizes(), true);
		} },
		{ "ige.every-size-to-260-blocks.separate", [] {
			return CheckIgeSizes(EverySize(260), false);
		} },
		{ "ige.every-size-to-260-blocks.in-place", [] {
			return CheckIgeSizes(EverySize(260), true);
		} },
		{ "ige.upload-messages.separate", [] {
			return CheckIgeSizes({ 32832, 65600, 131136, 131152, 524368 }, false);
		} },
		{ "ige.upload-messages.in-place", [] {
			return CheckIgeSizes({ 32832, 65600, 131136, 131152, 524368 }, true);
		} },
		{ "ige.continuation-state", [] {
			return FirstFailure({
				CheckIgeContinuation(kBlock, kBlock),
				CheckIgeContinuation(kChunkBlocks * kBlock, 3 * kBlock),
				CheckIgeContinuation(67 * kBlock, 130 * kBlock),
			});
		} },
		{ "ige-decrypt.block.separate", [] {
			return CheckIgeDecryptSizes({ kBlock }, false);
		} },
		{ "ige-decrypt.block.in-place", [] {
			return CheckIgeDecryptSizes({ kBlock }, true);
		} },
		{ "ige-decrypt.every-size-to-260-blocks.separate", [] {
			return CheckIgeDecryptSizes(EverySize(260), false);
		} },
		{ "ige-decrypt.every-size-to-260-blocks.in-place", [] {
			return CheckIgeDecryptSizes(EverySize(260), true);
		} },
		{ "ige-decrypt.download-messages.separate", [] {
			return CheckIgeDecryptSizes(DownloadMessageSizes(), false);
		} },
		{ "ige-decrypt.download-messages.in-place", [] {
			return CheckIgeDecryptSizes(DownloadMessageSizes(), true);
		} },
		{ "ige-decrypt.continuation-state", [] {
			return FirstFailure({
				CheckIgeDecryptContinuation(kBlock, kBlock),
				CheckIgeDecryptContinuation(
					kChunkBlocks * kBlock,
					3 * kBlock),
				CheckIgeDecryptContinuation(67 * kBlock, 130 * kBlock),
			});
		} },
		{ "ctr.empty", [] {
			return CheckCtrCalls(
				RandomCounter(1),
				{ 0, 5, 0, 0, 11, 0, 16, 0 },
				1);
		} },
		{ "ctr.partial", [] {
			return CheckCtrCalls(
				RandomCounter(2),
				{ 1, 15, 7, 9, 3, 1, 12, 5, 14 },
				2);
		} },
		{ "ctr.exact-block", [] {
			return CheckCtrCalls(
				RandomCounter(3),
				{ 16, 32, 5, 11, 16, 48 },
				3);
		} },
		{ "ctr.multi-chunk", [] {
			return CheckCtrCalls(
				RandomCounter(4),
				{ 1024, 1023, 1025, 2064, 7, 1033, 4089, 128 * 1024 + 5 },
				4);
		} },
		{ "ctr.mixed-splits", [] {
			return CheckCtrCalls(
				RandomCounter(5),
				MixedSplitSizes(256 * 1024),
				5);
		} },
		{ "ctr.split-equals-one-call", [] {
			const auto total = 300 * 1024 + 7;
			return FirstFailure({
				CheckCtrCalls(RandomCounter(6), { total }, 6),
				CheckCtrCalls(RandomCounter(6), MixedSplitSizes(total), 6),
			});
		} },
		{ "ctr.carry-low-word", [] {
			return FirstFailure({
				CheckCtrCalls(LowWordCarryCounter(0xF0), { 200, 3, 5000, 77 }, 7),
				CheckCtrCalls(LowWordCarryCounter(0xFF), { 9, 4096 + 3 }, 8),
				CheckCtrCalls(LowWordCarryCounter(0xC0), { 128 * 1024 }, 9),
			});
		} },
		{ "ctr.carry-full-counter", [] {
			return FirstFailure({
				CheckCtrCalls(FullCarryCounter(0xF0), { 33, 4096, 1 }, 10),
				CheckCtrCalls(FullCarryCounter(0xFF), { 15, 2, 1040 }, 11),
				CheckCtrCalls(FullCarryCounter(0xC0), { 128 * 1024 }, 12),
			});
		} },
		{ "ctr.transport-stream", [] {
			return CheckCtrCalls(RandomCounter(13), TransportStreamSizes(), 13);
		} },
		{ "storage-ctr.boundaries", [] {
			return CheckStorageCtrSizes(
				RandomCounter(20),
				0,
				StorageBoundarySizes(),
				20);
		} },
		{ "storage-ctr.offsets", [] {
			return FirstFailure({
				CheckStorageCtrSizes(
					RandomCounter(21),
					kBlock,
					{ kBlock, 4096 },
					21),
				CheckStorageCtrSizes(
					RandomCounter(22),
					4096,
					{ 65536 + kBlock },
					22),
				CheckStorageCtrSizes(
					RandomCounter(23),
					512 * 1024,
					{ 512 * 1024 },
					23),
			});
		} },
		{ "storage-ctr.carry-low-word", [] {
			return FirstFailure({
				CheckStorageCtrSizes(
					LowWordCarryCounter(0xF0),
					0,
					{ 4096 },
					24),
				CheckStorageCtrSizes(
					LowWordCarryCounter(0xFF),
					8 * kBlock,
					{ 64 * 1024 },
					25),
			});
		} },
		{ "storage-ctr.carry-full-counter", [] {
			return FirstFailure({
				CheckStorageCtrSizes(FullCarryCounter(0xF0), 0, { 4096 }, 26),
				CheckStorageCtrSizes(
					FullCarryCounter(0xFF),
					0,
					{ 32 * 1024 },
					27),
				CheckStorageCtrSizes(
					FullCarryCounter(0xC0),
					1024,
					{ kBlock },
					28),
			});
		} },
		{ "storage-ctr.split-equals-one-call", [] {
			return FirstFailure({
				CheckStorageCtrSplit(RandomCounter(29), kBlock, 4096, 29),
				CheckStorageCtrSplit(
					RandomCounter(30),
					kStorageChunkBlocks * kBlock,
					77 * kBlock,
					30),
				CheckStorageCtrSplit(
					FullCarryCounter(0xF8),
					9 * kBlock,
					300 * kBlock,
					31),
			});
		} },
	};
}

} // namespace

int main() {
	return Test::NamedChecks::Run(Checks());
}
