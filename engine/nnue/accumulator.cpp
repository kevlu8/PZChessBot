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

#include "accumulator.hpp"

// pp bits for files
constexpr Bitboard PAWN_PAIR_FILES[] = {
	FileABits | FileBBits,
	FileABits | FileBBits | FileCBits,
	FileBBits | FileCBits | FileDBits,
	FileCBits | FileDBits | FileEBits,
	FileDBits | FileEBits | FileFBits,
	FileEBits | FileFBits | FileGBits,
	FileFBits | FileGBits | FileHBits,
	FileGBits | FileHBits
};

int pp_index(bool perspective, Square kingsq, Piece first, Piece second, Square src, Square dst) {
	if (perspective) {
		first = (Piece)(first ^ 8);
		second = (Piece)(second ^ 8);
		src = (Square)(src ^ 56);
		dst = (Square)(dst ^ 56);
	}

	if ((kingsq & 7) >= FILE_E) {
		src = (Square)(src ^ 7);
		dst = (Square)(dst ^ 7);
	}

	int a = 48 * (first >> 3) + src - SQ_A2;
	int b = 48 * (second >> 3) + dst - SQ_A2;
	int m = std::max(a, b);
	return m * (m - 1) / 2 + std::min(a, b);
}

void compute_threat_updates(const Network &net, const Position &before, const Position &after, Bitboard changed, AccumulatorManager::ThreatUpdate &tu) {
	Square wkingsq = (Square)arch::tzcnt(before.piece_boards[KING] & before.piece_boards[OCC(WHITE)]);
	Square bkingsq = (Square)arch::tzcnt(before.piece_boards[KING] & before.piece_boards[OCC(BLACK)]);

	Bitboard before_occ = before.piece_boards[OCC(WHITE)] | before.piece_boards[OCC(BLACK)];
	Bitboard after_occ = after.piece_boards[OCC(WHITE)] | after.piece_boards[OCC(BLACK)];

	auto attackers_to = [](const Position &pos, Square sq, Bitboard occ) {
		return (rook_attacks(sq, occ) & (pos.piece_boards[ROOK] | pos.piece_boards[QUEEN]))
		     | (bishop_attacks(sq, occ) & (pos.piece_boards[BISHOP] | pos.piece_boards[QUEEN]))
		     | (knight_attacks(sq) & pos.piece_boards[KNIGHT])
		     | (pawn_attacks(sq, BLACK) & pos.piece_boards[PAWN] & pos.piece_boards[OCC(WHITE)])
		     | (pawn_attacks(sq, WHITE) & pos.piece_boards[PAWN] & pos.piece_boards[OCC(BLACK)]);
	};

	// Handle squares that changed occ by the move
	Bitboard common_occ = before_occ & after_occ;
	Bitboard affected = changed, squares = changed;
	while (squares) {
		Square sq = (Square)arch::tzcnt(squares);
		affected |= attackers_to(before, sq, common_occ);

		squares = arch::blsr(squares);
	}
	affected &= before_occ | after_occ; // only care about squares that have pieces

	while (affected) {
		Square src = (Square)arch::tzcnt(affected);

		Piece old_piece = before.mailbox[src];
		Piece new_piece = after.mailbox[src];

		// we don't count king attacks
		Bitboard old_attacks = (old_piece & 7) == KING ? 0 : calc_attacks(old_piece, src, before_occ) & before_occ & ~before.piece_boards[KING];
		Bitboard new_attacks = (new_piece & 7) == KING ? 0 : calc_attacks(new_piece, src, after_occ) & after_occ & ~after.piece_boards[KING];

		// if the piece didn't move then we only care about the attacks that changed, otherwise recompute all the attacks
		Bitboard removed = old_piece != new_piece ? old_attacks : old_attacks & (~new_attacks | changed);
		Bitboard added = old_piece != new_piece ? new_attacks : new_attacks & (~old_attacks | changed);
		while (removed) {
			Square dst = (Square)arch::tzcnt(removed);
			removed = arch::blsr(removed);
			int w_t_index = threat_index(WHITE, wkingsq, old_piece, before.mailbox[dst], src, dst);
			int b_t_index = threat_index(BLACK, bkingsq, old_piece, before.mailbox[dst], src, dst);
			tu.remove(net, w_t_index, b_t_index);
		}
		while (added) {
			Square dst = (Square)arch::tzcnt(added);
			added = arch::blsr(added);
			int w_t_index = threat_index(WHITE, wkingsq, new_piece, after.mailbox[dst], src, dst);
			int b_t_index = threat_index(BLACK, bkingsq, new_piece, after.mailbox[dst], src, dst);
			tu.add(net, w_t_index, b_t_index);
		}

		affected = arch::blsr(affected);
	}

	Bitboard old_p = before.piece_boards[PAWN] & ~(Rank1Bits | Rank8Bits);
	Bitboard new_p = after.piece_boards[PAWN] & ~(Rank1Bits | Rank8Bits);

	// capts can change color of "pawn" on same square
	Bitboard changed_p = changed & (old_p | new_p);
	while (changed_p) {
		Square src = (Square)arch::tzcnt(changed_p);
		changed_p = arch::blsr(changed_p);
		Bitboard src_bit = square_bits(src);
		Bitboard files = PAWN_PAIR_FILES[src & 7];

		if (old_p & src_bit) {
			old_p ^= src_bit;
			Bitboard removed = old_p & files;
			while (removed) {
				Square dst = (Square)arch::tzcnt(removed);
				removed = arch::blsr(removed);
				int w_p_index = pp_index(WHITE, wkingsq, before.mailbox[src], before.mailbox[dst], src, dst);
				int b_p_index = pp_index(BLACK, bkingsq, before.mailbox[src], before.mailbox[dst], src, dst);
				tu.remove(net, w_p_index, b_p_index);
			}
		}

		if (new_p & src_bit) {
			new_p ^= src_bit;
			Bitboard added = new_p & files;
			while (added) {
				Square dst = (Square)arch::tzcnt(added);
				added = arch::blsr(added);
				int w_p_index = pp_index(WHITE, wkingsq, after.mailbox[src], after.mailbox[dst], src, dst);
				int b_p_index = pp_index(BLACK, bkingsq, after.mailbox[src], after.mailbox[dst], src, dst);
				tu.add(net, w_p_index, b_p_index);
			}
		}
	}
}

void AccumulatorManager::AccumulatorPair::update_add(const Network &net, Square sq, PieceType pt, bool side, int wbucket, int bbucket) {
	uint16_t w_index = calculate_index(sq, pt, side, 0, wbucket);
	uint16_t b_index = calculate_index(sq, pt, side, 1, bbucket);
	for (int i = 0; i < L1_SIZE; i++) {
		w_acc.val[i] += net.accumulator_weights[w_index][i];
		b_acc.val[i] += net.accumulator_weights[b_index][i];
	}
}

void AccumulatorManager::AccumulatorPair::update_sub(const Network &net, Square sq, PieceType pt, bool side, int wbucket, int bbucket) {
	uint16_t w_index = calculate_index(sq, pt, side, 0, wbucket);
	uint16_t b_index = calculate_index(sq, pt, side, 1, bbucket);
	for (int i = 0; i < L1_SIZE; i++) {
		w_acc.val[i] -= net.accumulator_weights[w_index][i];
		b_acc.val[i] -= net.accumulator_weights[b_index][i];
	}
}

void AccumulatorManager::full_refresh(Position &pos, int index) {
	// Init the first accumulator so we have a basepoint
	for (int i = 0; i < L1_SIZE; i++) {
		accs[index].w_acc.val[i] = net.accumulator_biases[i];
		accs[index].b_acc.val[i] = net.accumulator_biases[i];
	}

	Square wkingsq = (Square)arch::tzcnt(pos.piece_boards[KING] & pos.piece_boards[OCC(WHITE)]);
	Square bkingsq = (Square)arch::tzcnt(pos.piece_boards[KING] & pos.piece_boards[OCC(BLACK)]);
	int winbucket = IBUCKET_LAYOUT[wkingsq];
	int binbucket = IBUCKET_LAYOUT[bkingsq ^ 56];
	accs[index].winbucket = winbucket;
	accs[index].binbucket = binbucket;

	for (uint16_t i = 0; i < 64; i++) {
		Piece piece = pos.mailbox[i];
		bool side = piece >> 3; // 1 = black, 0 = white
		PieceType pt = PieceType(piece & 7);

		if (piece != NO_PIECE) {
			// Add to accumulator
			accs[index].update_add(net, (Square)i, pt, side, winbucket, binbucket);
		}
	}

	refresh_threats(pos, index, WHITE);
	refresh_threats(pos, index, BLACK);
	accs[index].correct[WHITE] = accs[index].correct[BLACK] = true;
}

void AccumulatorManager::refresh_threats(Position &pos, int index, bool perspective) {
	Accumulator &acc = perspective == WHITE ? accs[index].w_threats : accs[index].b_threats;
	std::fill(acc.val, acc.val + L1_SIZE, 0);

	Square kingsq = (Square)arch::tzcnt(pos.piece_boards[KING] & pos.piece_boards[OCC(perspective)]);
	Bitboard occ = pos.piece_boards[OCC(WHITE)] | pos.piece_boards[OCC(BLACK)];
	for (int i = 0; i < 64; i++) {
		Piece piece = pos.mailbox[i];
		if (piece == NO_PIECE) continue;

		Bitboard attacks = calc_attacks(piece, (Square)i, occ) & occ;
		while (attacks) {
			Square dst = (Square)arch::tzcnt(attacks);
			int t_index = threat_index(perspective, kingsq, piece, pos.mailbox[dst], (Square)i, dst);
			if (t_index >= 0) {
				for (int k = 0; k < L1_SIZE; k++) {
					acc.val[k] += net.threat_weights[t_index][k];
				}
			}
			attacks = arch::blsr(attacks);
		}
	}

	Bitboard pawns = pos.piece_boards[PAWN] & ~(Rank1Bits | Rank8Bits);
	while (pawns) {
		Square src = (Square)arch::tzcnt(pawns);
		pawns = arch::blsr(pawns);
		Bitboard pairs = pawns & PAWN_PAIR_FILES[src & 7];
		while (pairs) {
			Square dst = (Square)arch::tzcnt(pairs);
			pairs = arch::blsr(pairs);
			int idx = pp_index(perspective, kingsq, pos.mailbox[src], pos.mailbox[dst], src, dst);
			for (int k = 0; k < L1_SIZE; k++) {
				acc.val[k] += net.threat_weights[idx][k];
			}
		}
	}
	accs[index].threats_correct[perspective] = true;
}

// tile apply updates
template<typename T>
void apply_updates(Accumulator &acc, const Accumulator &prev, const T *const *adds, int nadds, const T *const *removes, int nremoves) {
	auto load = [](const T *weights) {
		if constexpr (sizeof(T) == 1)
			return simd::load_i8_i16(weights);
		else
			return simd::load_ivec((const ivec *)weights);
	};

	constexpr int TILE = 8;
	static_assert(L1_SIZE % (TILE * SHORTS_PER_VEC) == 0);
	for (int k = 0; k < L1_SIZE; k += TILE * SHORTS_PER_VEC) {
		ivec sums[TILE];
		for (int v = 0; v < TILE; v++)
			sums[v] = simd::load_ivec((const ivec *)&prev.val[k + v * SHORTS_PER_VEC]);
		for (int j = 0; j < nadds; j++) {
			for (int v = 0; v < TILE; v++)
				sums[v] = simd::add_i16(sums[v], load(adds[j] + k + v * SHORTS_PER_VEC));
		}
		for (int j = 0; j < nremoves; j++) {
			for (int v = 0; v < TILE; v++)
				sums[v] = simd::sub_i16(sums[v], load(removes[j] + k + v * SHORTS_PER_VEC));
		}
		for (int v = 0; v < TILE; v++)
			simd::store_ivec((ivec *)&acc.val[k + v * SHORTS_PER_VEC], sums[v]);
	}
}

void AccumulatorManager::refresh_finny(Position &pos, int index, bool perspective) {
	int bucket = perspective == WHITE ? accs[index].winbucket : accs[index].binbucket;
	Accumulator &cached = perspective == WHITE ? finny.accs[bucket].w_acc : finny.accs[bucket].b_acc;
	Accumulator &acc = perspective == WHITE ? accs[index].w_acc : accs[index].b_acc;

	const int16_t *adds[64], *removes[64];
	int nadds = 0, nremoves = 0;
	Bitboard *boards = finny.piece_boards[bucket][perspective];
	Bitboard changed = 0;
	for (int i = 0; i < 8; i++) {
		changed |= boards[i] ^ pos.piece_boards[i];
		boards[i] = pos.piece_boards[i];
	}

	while (changed) {
		int i = arch::tzcnt(changed);
		changed = arch::blsr(changed);
		Piece piece = pos.mailbox[i];
		Piece &prev_piece = finny.mailboxes[bucket][perspective][i];

		if (piece != NO_PIECE) {
			int p_index = calculate_index((Square)i, PieceType(piece & 7), piece >> 3, perspective, bucket);
			adds[nadds++] = net.accumulator_weights[p_index];
		}
		if (prev_piece != NO_PIECE) {
			int p_index = calculate_index((Square)i, PieceType(prev_piece & 7), prev_piece >> 3, perspective, bucket);
			removes[nremoves++] = net.accumulator_weights[p_index];
		}
		prev_piece = piece;
	}

	apply_updates(acc, cached, adds, nadds, removes, nremoves);
	cached = acc;
	accs[index].correct[perspective] = true;
}

void AccumulatorManager::apply_lazy(Position &pos) {
	for (int perspective = WHITE; perspective <= BLACK; perspective++) {
		if (!current().correct[perspective]) {
			int index = idx;
			while (index > 0 && !accs[index].correct[perspective]) {
				int bucket = perspective == WHITE ? accs[index].winbucket : accs[index].binbucket;
				int prev_bucket = perspective == WHITE ? accs[index-1].winbucket : accs[index-1].binbucket;
				if (bucket != prev_bucket) break;
				index--;
			}

			if (!accs[index].correct[perspective]) {
				refresh_finny(pos, idx, perspective);
			} else {
				for (int i = index + 1; i <= idx; i++) {
					auto &u = psqtupdates[i];
					int *deltas = perspective == WHITE ? u.w_deltas : u.b_deltas;
					Accumulator &acc = perspective == WHITE ? accs[i].w_acc : accs[i].b_acc;
					Accumulator &prev = perspective == WHITE ? accs[i-1].w_acc : accs[i-1].b_acc;
					if (u.deltas == 2) {
						// -+
						for (int k = 0; k < L1_SIZE; k++) {
							acc.val[k] = prev.val[k] - net.accumulator_weights[deltas[0]][k] + net.accumulator_weights[deltas[1]][k];
						}
					} else if (u.deltas == 3) {
						// --+
						for (int k = 0; k < L1_SIZE; k++) {
							acc.val[k] = prev.val[k] - net.accumulator_weights[deltas[0]][k] - net.accumulator_weights[deltas[1]][k] + net.accumulator_weights[deltas[2]][k];
						}
					} else if (u.deltas == 4) {
						// --++
						for (int k = 0; k < L1_SIZE; k++) {
							acc.val[k] = prev.val[k] - net.accumulator_weights[deltas[0]][k] - net.accumulator_weights[deltas[1]][k] + net.accumulator_weights[deltas[2]][k] + net.accumulator_weights[deltas[3]][k];
						}
					}
					accs[i].correct[perspective] = true;
				}
			}
		}

		if (!current().threats_correct[perspective]) {
			int index = idx;
			while (index > 0 && !accs[index].threats_correct[perspective]) {
				int bucket = perspective == WHITE ? accs[index].winbucket : accs[index].binbucket;
				int prev_bucket = perspective == WHITE ? accs[index-1].winbucket : accs[index-1].binbucket;
				// threat indices only change when the king crosses the horizontal mirror
				if ((bucket ^ prev_bucket) & 1) break;
				index--;
			}

			if (!accs[index].threats_correct[perspective]) {
				refresh_threats(pos, idx, perspective);
			} else {
				for (int i = index + 1; i <= idx; i++) {
					auto &tu = threatupdates[i];
					if (!tu.computed) {
						compute_threat_updates(net, *tu.before, *tu.after, tu.changed, tu);
						tu.computed = true;
					}
					Accumulator &acc = perspective == WHITE ? accs[i].w_threats : accs[i].b_threats;
					const Accumulator &prev = perspective == WHITE ? accs[i-1].w_threats : accs[i-1].b_threats;
					if (perspective == WHITE)
						apply_updates(acc, prev, tu.w_adds, tu.widxa, tu.w_removes, tu.widxr);
					else
						apply_updates(acc, prev, tu.b_adds, tu.bidxa, tu.b_removes, tu.bidxr);
					accs[i].threats_correct[perspective] = true;
				}
			}
		}
	}
}

void AccumulatorManager::make_move(Position &pos, Move move, Position &pos_after) {
	idx++;
	AccumulatorPair &acc = accs[idx];
	acc.correct[WHITE] = acc.correct[BLACK] = false;
	acc.threats_correct[WHITE] = acc.threats_correct[BLACK] = false;
	auto &tu = threatupdates[idx];
	tu.clear();
	tu.before = &pos;
	tu.after = &pos_after;
	tu.computed = false;

	int winbucket = accs[idx - 1].winbucket;
	int binbucket = accs[idx - 1].binbucket;
	acc.winbucket = IBUCKET_LAYOUT[arch::tzcnt(pos_after.piece_boards[KING] & pos_after.piece_boards[OCC(WHITE)])];
	acc.binbucket = IBUCKET_LAYOUT[arch::tzcnt(pos_after.piece_boards[KING] & pos_after.piece_boards[OCC(BLACK)]) ^ 56];

	auto &u = psqtupdates[idx];
	u.deltas = 0;
	auto record = [&](Square sq, Piece piece) {
		PieceType pt = PieceType(piece & 7);
		int w = calculate_index(sq, pt, piece >> 3, WHITE, winbucket);
		int b = calculate_index(sq, pt, piece >> 3, BLACK, binbucket);
		u.w_deltas[u.deltas] = w;
		u.b_deltas[u.deltas] = b;
		u.deltas++;
		arch::prefetch(net.accumulator_weights[w]);
		arch::prefetch(net.accumulator_weights[b]);
	};

	tu.changed = square_bits(move.src()) | square_bits(move.dst());
	record(move.src(), pos.mailbox[move.src()]);
	if (move.type() == CASTLING) {
		int rank = pos.side == WHITE ? 0 : 56;
		Square king_dest = Square(rank + (move.src() < move.dst() ? SQ_G1 : SQ_C1));
		Square rook_dest = Square(rank + (move.src() < move.dst() ? SQ_F1 : SQ_D1));
		tu.changed |= square_bits(king_dest) | square_bits(rook_dest);
		record(move.dst(), pos.mailbox[move.dst()]);
		record(king_dest, pos_after.mailbox[king_dest]);
		record(rook_dest, pos_after.mailbox[rook_dest]);
		return;
	}

	if (move.type() == EN_PASSANT) {
		Square taken_pawn = Square((move.src() & 0b111000) | (move.dst() & 0b000111));
		tu.changed |= square_bits(taken_pawn);
		record(taken_pawn, pos.mailbox[taken_pawn]);
	} else if (pos.is_capture(move)) {
		record(move.dst(), pos.mailbox[move.dst()]);
	}

	record(move.dst(), pos_after.mailbox[move.dst()]);
}
