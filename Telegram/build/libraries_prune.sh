#!/usr/bin/env bash
# This file is part of Telegram Desktop,
# the official desktop application for the Telegram messaging service.
#
# For license and copyright information please follow this link:
# https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL

# tdesktop_rust rebuilds from the cached checkouts, so keep their sources, zero-byte .rs modules included.
# The Telegram build compiles the generated wallet_engine.cpp under the binding layout given second.
cd "$1" || exit
binding=$2
shift 2
sources=( '(' -path './tlottie/*' -o -path './wallet-engine/*' -o -path './tinyasr/*' -o -path './tinylid/*' -o -path './tmath/*' -o -path './tmarkdown/*' ')' ! -path '*/target/*' ! -path '*/.git/*' )
find . '(' '(' ! '(' "$@" -o -path "./$binding/src/wallet_engine/wallet_engine.cpp" -o '(' "${sources[@]}" ')' ')' -type f ')' -o '(' -empty ! '(' -type f "${sources[@]}" ')' ')' ')' -delete
