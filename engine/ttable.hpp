/*
 * PZChessBot, a UCI chess engine
 * Copyright (C) 2026 Kevin Lu and William Ma
 *
 * PZChessBot is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as
 * published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * PZChessBot is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with PZChessBot. If not, see <https://www.gnu.org/licenses/>.
 */

#pragma once

#include "includes.hpp"
#include "mem.hpp"
#include "move.hpp"

#define DEFAULT_TT_SIZE (16 * 1024 * 1024 / sizeof(TTable::TTBucket)) // 16 MB
#define TT_GEN_SZ 32

enum TTFlag {
	EXACT = 0,
	LOWER_BOUND = 1, // eval might be higher than stored value
	UPPER_BOUND = 2, // eval might be lower than stored value
	NONE = 3,
	TTPV = 4
};

struct TTable {
	struct TTEntry { // 2 + 2 + 4 + 1 + 1 + 1 = 10 bytes
		uint16_t key; // 2 bytes
		Move best_move; // 2 bytes
		Value eval, s_eval; // 2 + 2 bytes
		uint8_t depth; // 1 byte
		uint8_t flags; // 0: exact, 1: lower bound, 2: upper, 3: empty - 1 byte

		TTEntry() : key(0), best_move(NullMove), eval(-VALUE_INFINITE), s_eval(-VALUE_INFINITE), depth(0), flags(NONE) {}
		const bool valid() const { return flags != NONE; }
		const TTFlag bound() const { return TTFlag(flags & 3); }
		const bool ttpv() const { return (flags >> 2) & 1; }
		const uint8_t age() const { return flags >> 3; }
	};

	struct alignas(32) TTBucket {
		TTEntry entries[3]; // 3 * 10 = 30 bytes
		uint8_t pad[2]; // 2 bytes of padding to allow for better alignment (good compilers will do this automatically, but just to be sure)
	};

	TTEntry NO_ENTRY = TTEntry();

	TTBucket *TT = nullptr;
	size_t TT_SIZE = DEFAULT_TT_SIZE;
	uint8_t age = 0;

	void allocate(size_t size) {
		if (TT)
			large_free(TT, TT_SIZE * sizeof(TTBucket));
		TT_SIZE = size;
		TT = (TTBucket *)large_alloc(TT_SIZE * sizeof(TTBucket));
	}

	void clear_range(size_t worker, size_t workers) {
		size_t begin = TT_SIZE * worker / workers;
		size_t end = TT_SIZE * (worker + 1) / workers;
		for (size_t i = begin; i < end; i++)
			new (&TT[i]) TTBucket;
	}

	void inc_gen() { age = (age + 1) % TT_GEN_SZ; }

	TTable() = default;
	TTable(const TTable &) = delete;
	TTable &operator=(const TTable &) = delete;

	~TTable() {
		if (TT)
			large_free(TT, TT_SIZE * sizeof(TTBucket));
	}

	void store(uint64_t key, Value eval, Value s_eval, uint8_t depth, uint8_t bound, bool ttpv, Move best_move);

	std::optional<TTEntry> probe(uint64_t key);

	constexpr uint64_t mxsize() const { return TT_SIZE * 3; }
};

extern TTable ttable;
