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

#include "../includes.hpp"
#include "network.hpp"
#include "threats.hpp"
#include "../bitboard.hpp"

#define MAX_THREATS 93

struct AccumulatorManager {
	struct AccumulatorPair {
		int winbucket, binbucket;
		Accumulator w_acc, b_acc; // Biases and PSQT weights
		Accumulator w_threats, b_threats;
		bool correct[2] = {};
		bool threats_correct[2] = {};

		void update_add(const Network &net, Square sq, PieceType pt, bool side, int wbucket, int bbucket);
		void update_sub(const Network &net, Square sq, PieceType pt, bool side, int wbucket, int bbucket);
	};

	struct PSQTUpdate {
		int w_deltas[4], b_deltas[4];
		int deltas = 0;
	};

	struct ThreatUpdate {
		const int8_t *w_adds[MAX_THREATS], *w_removes[MAX_THREATS];
		const int8_t *b_adds[MAX_THREATS], *b_removes[MAX_THREATS];
		int widxa = 0, widxr = 0, bidxa = 0, bidxr = 0;
		const Position *before = nullptr, *after = nullptr;
		Bitboard changed = 0;
		bool computed = false;

		void clear() {
			widxa = widxr = bidxa = bidxr = 0;
		}

		const int8_t *prefetch(const int8_t *weights) {
			for (int i = 0; i < 4; i++)
				arch::prefetch(weights + 64 * i);
			return weights;
		}

		void add(const Network &net, int w, int b) {
			if (w >= 0) w_adds[widxa++] = prefetch(net.threat_weights[w]);
			if (b >= 0) b_adds[bidxa++] = prefetch(net.threat_weights[b]);
		}

		void remove(const Network &net, int w, int b) {
			if (w >= 0) w_removes[widxr++] = prefetch(net.threat_weights[w]);
			if (b >= 0) b_removes[bidxr++] = prefetch(net.threat_weights[b]);
		}
	};

	struct Cache {
		struct Entry {
			Accumulator w_acc, b_acc;
		};

		Entry accs[NINPUTS * 2];
		Bitboard piece_boards[NINPUTS * 2][2][8] = {};
		Piece mailboxes[NINPUTS * 2][2][64];

		explicit Cache(const Network &net) {
			std::fill(&mailboxes[0][0][0], &mailboxes[0][0][0] + NINPUTS * 2 * 2 * 64, NO_PIECE);

			for (int i = 0; i < NINPUTS * 2; i++) {
				for (int j = 0; j < L1_SIZE; j++) {
					accs[i].w_acc.val[j] = net.accumulator_biases[j];
					accs[i].b_acc.val[j] = net.accumulator_biases[j];
				}
			}
		}
	};

	const Network &net;
	AccumulatorPair accs[MAX_PLY + 5];
	int idx = 0;
	PSQTUpdate psqtupdates[MAX_PLY + 5]; // Stores the changed indices for each move - updates[i] stores the changes from accs[i-1] to accs[i]
	ThreatUpdate threatupdates[MAX_PLY + 5]; // Stores the changed threat weight rows for each move
	Cache finny;

	AccumulatorManager(const AccumulatorManager &) = delete;

	AccumulatorManager(Position &pos, const Network &net) : net(net), finny(net) {
		full_refresh(pos, 0);
	}

	AccumulatorPair &current() {
		return accs[idx];
	}

	/**
	 * Recomputes the accumulator at index i from scratch based on the given position.
	 */
	void full_refresh(Position &pos, int index);

	/**
	 * Recomputes the PSQT accumulator for one perspective using finny tables
	 */
	void refresh_finny(Position &pos, int index, bool perspective);

	/**
	 * Recomputes the threat accumulator for one perspective.
	 */
	void refresh_threats(Position &pos, int index, bool perspective);

	/**
	 * Updates the accumulator stack
	 */
	void apply_lazy(Position &pos);

	/**
	 * Records piece and threat changes between pos and pos_after for lazy updates.
	 */
	void make_move(Position &pos, Move move, Position &pos_after);

	/**
	 * Reverts previously made move, restoring the previous accumulator. There are no safeguards to
	 * prevent popping past the beginning.
	 */
	void pop_move() {
		idx--;
	}
};
