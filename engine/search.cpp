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

#include "search.hpp"
#include "params.hpp"
#include "wdl.hpp"
#include <utility>

#define MOVENUM(x) ((((#x)[1] - '1') << 12) | (((#x)[0] - 'a') << 8) | (((#x)[3] - '1') << 4) | ((#x)[2] - 'a'))

uint64_t mx_nodes = 1e18; // Maximum nodes to search
bool stop_search = true;
std::chrono::steady_clock::time_point start;
int64_t mxtime = 1e18; // Hard limit
int64_t remtime = 1e18, inc = 0; // used to calculate soft limit
bool minimal = false, show_wdl = false, do_softnodes = false, do_datagen = false;
std::stringstream last_line;

uint16_t num_threads = 1;

std::atomic<uint64_t> nodecnt[64][64] = {{}};
NodeCounter nodes[MAX_THREADS];
std::atomic<uint64_t> tbhits = 0;

std::unordered_set<uint16_t> tb_moves, searchmoves;

uint64_t perft(Position &pos, int depth) {
	if (depth == 0)
		return 1;
	pzstd::vector<Move> moves;
	pos.legal_moves(moves);
	uint64_t cnt = 0;
	for (Move &move : moves) {
		if (!pos.is_legal(move))
			continue;

		if (depth > 1) {
			Position pos_after = pos;
			pos_after.make_move(move);

			cnt += perft(pos_after, depth - 1);
		} else {
			cnt++;
		}
	}
	return cnt;
}

/**
 * Determines the amount of depth to reduce the search by, given the move's index and the remaining depth
 *
 * See https://www.chessprogramming.org/Late_Move_Reductions
 */
float logtable[250][MAX_PLY+8];

__attribute__((constructor(104))) void init_lmr() {
	for (int i = 1; i < 250; i++) {
		for (int d = 1; d <= MAX_PLY; d++) {
			logtable[i][d] = log(i) * log(d);
		}
	}
}

/**
 * MVV_LVA (most valuable victim - least valuable attacker) is a metric for move ordering that helps
 * sort captures and promotions. We basically sort high-value captures first, and low-value captures
 * last.
 *
 * Currently only used in quiescence search in favor of MVV+CaptHist in the main search
 */
Value MVV_LVA[6][6];

__attribute__((constructor(105))) void init_mvvlva() {
	for (int i = 0; i < 6; i++) {
		for (int j = 0; j < 6; j++) {
			if (i == KING)
				MVV_LVA[i][j] = QueenValue * 13 + 1; // Prioritize over all other captures
			else
				MVV_LVA[i][j] = PieceValue[i] * 13 - PieceValue[j];
		}
	}
}

/**
 * Select the next move from the list of scored moves
 *
 * This function uses a basic partial selection-sort-like algorithm to select the move with
 * the highest score. It then swaps the move to the back of the list, reducing the effective
 * time of the list by 1/2.
 *
 * This approach is chosen because a lot of the time, we only need the top few moves from the
 * list to produce a cutoff.
 */
Move next_move(pzstd::vector<std::pair<Move, int>> &scores, int &end) {
	if (end == 0)
		return NullMove; // Ran out
	Move best_move = NullMove;
	int best_score = -2147483647;
	int idx = 0;
	for (int i = 0; i < end; i++) {
		if (scores[i].second > best_score) {
			best_score = scores[i].second;
			best_move = scores[i].first;
			idx = i;
		}
	}
	swap(scores[idx], scores[--end]);
	return best_move;
}

/**
 * Convert a score to a TTable-storable score
 *
 * Because our search function returns mate scores as an absolute mate-in-ply,
 * we need to convert them to a relative mate score for storage in the TTable.
 *
 * Note that returning relative mate scores is fundamentally incompatible with the
 * alpha-beta search algorithm, hence why this conversion is necessary.
 */
Value score_to_tt(Value score, int ply) {
	if (score >= VALUE_WIN) {
		return score + ply;
	} else if (score <= -VALUE_WIN) {
		return score - ply;
	} else {
		return score;
	}
}

/**
 * Convert a TTable-stored score to a search-returnable score
 */
Value tt_to_score(Value score, int ply) {
	if (score >= VALUE_WIN) {
		return score - ply;
	} else if (score <= -VALUE_WIN) {
		return score + ply;
	} else {
		return score;
	}
}

/**
 * Get the history score bonus for a given depth
 */
Value hist_bonus(int depth, int quad, int lin, int const_val) {
	return std::clamp(quad * depth * depth / 32 + lin * depth - const_val, 0, 1896);
}

/**
 * Get the usage of the transposition table
 *
 * Used for UCI output. This function samples the first 1024 entries of the TTable
 * then counts how many are occupied.
 */
double get_ttable_sz() {
	int cnt = 0;
	for (int i = 0; i < 1024; i++) {
		if (i >= ttable.TT_SIZE)
			break;
		if (ttable.TT[i].entries[0].valid() && ttable.TT[i].entries[0].age() == ttable.age)
			cnt++;
		if (ttable.TT[i].entries[1].valid() && ttable.TT[i].entries[1].age() == ttable.age)
			cnt++;
		if (ttable.TT[i].entries[2].valid() && ttable.TT[i].entries[2].age() == ttable.age)
			cnt++;
	}
	return cnt / (3.0 * 1024);
}

/**
 * Convert a score to UCI format
 *
 * UCI format requires mate scores to be represented as "mate N" where N is full-moves to
 * mate. Thus, we need to convert our internal representation to this format.
 */
std::string score_to_uci(Value score) {
	if (score >= VALUE_MATE_MAX_PLY) {
		return "mate " + std::to_string((VALUE_MATE - score + 1) / 2);
	} else if (score <= -VALUE_MATE_MAX_PLY) {
		return "mate " + std::to_string((-VALUE_MATE - score) / 2);
	} else if (abs(score) >= VALUE_TB_WIN_MAX_PLY) {
		return "cp " + std::to_string(score);
	} else {
		if (!do_datagen)
			return "cp " + std::to_string(int(score / NormalizeToPawnValue));
		else
			return "cp " + std::to_string(score);
	}
}

/**
 * Checks if a score is valid
 */
bool is_valid_score(Value score) {
	return score > -VALUE_INFINITE && score < VALUE_INFINITE && score != VALUE_NONE;
}

/**
 * Perform the quiescence search
 *
 * Quiescence search is a technique to avoid the horizon effect, where the evaluation function
 * incorrectly evaluates a position because it is not stable (e.g. there is a hanging queen).
 * In this function, we search only captures and promotions, and return the best score.
 *
 * We also use stand pat to optimize the search further. If we are satisfied with our position,
 * we can stop searching captures (which may actually worsen our position) and instead directly
 * return our evaluation.
 *
 * TODO:
 * - Late move reduction (instead of reducing depth, we reduce the search window) (not a known technique, maybe worth trying?)
 */
Value quiesce(Position &pos, ThreadInfo &ti, SSEntry *ss, Value alpha, Value beta, int side, int ply, bool pv = false) {
	auto cur_nodes = ++nodes[ti.id];

	if (pv)
		ti.pvlen[ply] = 0;

	if (stop_search)
		return 0;

	if (ti.is_main) {
		if (!(cur_nodes & 1023)) {
			// The time check is relatively expensive and thus only performed every 1024 nodes
			auto time = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
			if (time > mxtime) {
				stop_search = true;
				return 0;
			}
		}

		if (!do_softnodes && cur_nodes > mx_nodes) {
			stop_search = true;
			return 0;
		} else if (do_softnodes && mx_nodes < 1e15 && cur_nodes > mx_nodes * 50) {
			stop_search = true;
			return 0;
		}
	}

	RepetitionHandler &rp = ti.rp;

	bool in_check = pos.checkers[pos.side];

	// Threefold or 50 move rule
	if (rp.threefold(ply, pos.zobrist_without_ep()) || pos.halfmove >= 100 || pos.insufficient_material()) {
		if (pos.halfmove >= 100 && in_check) {
			// checkmate on 50move rule
			pzstd::vector<Move> moves;
			pos.legal_moves(moves);
			bool mate = true;
			for (Move &move : moves) {
				if (pos.is_legal(move)) {
					mate = false;
					break;
				}
			}
			if (mate) return -VALUE_MATE + ply;
		}

		return 0;
	}

	if (ply >= MAX_PLY)
		return eval(pos, ti.am) * side; // Just in case

	// Check for TTable cutoff
	auto tentry = ttable.probe(pos.zobrist);
	Value tteval = -VALUE_INFINITE;
	if (tentry && is_valid_score(tentry->eval))
		tteval = tt_to_score(tentry->eval, ply);
	if (!pv && tentry && is_valid_score(tteval)) {
		if (tentry->bound() == EXACT)
			return tteval;
		if (tentry->bound() == LOWER_BOUND) {
			if (tteval >= beta)
				return tteval;
		}
		if (tentry->bound() == UPPER_BOUND) {
			if (tteval <= alpha)
				return tteval;
		}
	}

	// Do evaluation and corrections
	Value stand_pat = -VALUE_INFINITE;
	Value raw_eval = -VALUE_INFINITE;
	if (!in_check) {
		stand_pat = tentry && is_valid_score(tentry->s_eval) ? tentry->s_eval : eval(pos, ti.am) * side;
		raw_eval = stand_pat;
		stand_pat = adjust_eval_50mr(pos, stand_pat);
		ti.thread_corrhist.apply_correction(pos, ss, ply, stand_pat);
		if (tentry && is_valid_score(tteval) && abs(tteval) < VALUE_WIN && tentry->bound() != (tteval > stand_pat ? UPPER_BOUND : LOWER_BOUND))
			stand_pat = tteval;
		if (!tentry)
			ttable.store(pos.zobrist, -VALUE_INFINITE, raw_eval, 0, NONE, false, NullMove);
	}

	// If we are too good, return the score
	if (stand_pat >= beta)
		return stand_pat;
	if (stand_pat > alpha)
		alpha = stand_pat;

	MovePicker mp(pos, &ti.thread_hist, !in_check);

	Value best = stand_pat;
	Move best_move = NullMove;

	int alpha_raise = 0;

	Move move = NullMove;
	int moves_searched = 0;

	TTFlag ttf = UPPER_BOUND;

	Value futility = stand_pat + qsfp_margin();

	while ((move = mp.next()) != NullMove) {
		if (!pos.is_legal(move))
			continue;

		mp.skip_quiets(); // in case we were searching evasions, if we reach here that means we have found one. So, we can skip all other quiets.

		if (best > -VALUE_WIN) {
			if (!pos.see(move, qs_see())) {
				/**
				 * QSearch SEE pruning
				 *
				 * In the QSearch, we don't care too much about missing tactics. So, we can
				 * be more aggressive with our pruning. If a capture loses material, we can
				 * discard it directly.
				 */
				continue;
			} else if (!in_check) {
				/**
				 * QS Futility pruning
				 *
				 * If we are not in check and our stand pat score is very bad, we skip captures
				 * that are equal or worse.
				 */
				if (futility <= alpha && !pos.see(move, 1)) {
					best = std::max(best, futility);
					continue;
				}
			}
		}

		ss->move = move;
		ss->captured = (PieceType)(pos.mailbox[move.dst()] & 7);
		ss->piece = (PieceType)(pos.mailbox[move.src()] & 7);
		ss->cont_hist = &ti.thread_hist.cont_hist[pos.side][pos.mailbox[move.src()] & 7][move.dst()];
		ss->corr_hist = &ti.thread_corrhist.corrhist_cont[pos.side][pos.mailbox[move.src()] & 7][move.dst()];

		Position pos_after = pos;
		pos_after.make_move(move, &ttable);

		rp.push_hash(pos_after.zobrist_without_ep());
		ti.am.make_move(pos, move, pos_after);

		Value score = -quiesce(pos_after, ti, ss + 1, -beta, -alpha, -side, ply + 1, pv);

		ti.am.pop_move();
		rp.pop_hash();

		ss->move = NullMove;
		ss->captured = NO_PIECETYPE;
		ss->piece = NO_PIECETYPE;
		ss->cont_hist = nullptr;
		ss->corr_hist = nullptr;

		if (stop_search)
			return 0;

		if (score > best) {
			if (score > alpha) {
				ttf = EXACT;
				alpha = score;

				if (score < beta) {
					ti.pvtable[ply][0] = move;
					ti.pvlen[ply] = ti.pvlen[ply + 1] + 1;
					for (int j = 0; j < ti.pvlen[ply + 1]; j++) {
						ti.pvtable[ply][j + 1] = ti.pvtable[ply + 1][j];
					}
				}
			}
			best = score;
			best_move = move;
		}

		if (score >= beta) {
			ttf = LOWER_BOUND;
			break;
		}

		moves_searched++;
	}

	if (in_check && best == -VALUE_INFINITE) {
		return -VALUE_MATE + ply;
	}

	if (!pv && abs(best) < VALUE_WIN && abs(beta) < VALUE_WIN && best >= beta) {
		// Fail firm in qsearch (avoiding overflow too)
		best = best + (beta - best) / 2;
	}

	Move tt_move = best_move != NullMove ? best_move : (tentry ? tentry->best_move : NullMove);
	ttable.store(pos.zobrist, score_to_tt(best, ply), raw_eval, 0, ttf, pv, tt_move);

	return best;
}

template<bool pv, bool root=false>
Value negamax(Position &pos, ThreadInfo &ti, SSEntry *ss, int depth, Value alpha = -VALUE_INFINITE, Value beta = VALUE_INFINITE, int side = 1, bool cutnode = false, int ply = 0) {
	RepetitionHandler &rp = ti.rp;

	if (ply >= MAX_PLY)
		return eval(pos, ti.am) * side;

	if (pv) {
		ti.pvlen[ply] = 0;
		ti.seldepth = std::max(ti.seldepth, ply);
	}

	auto cur_nodes = ++nodes[ti.id];

	if (stop_search)
		return 0;

	if (ti.is_main) {
		if (!(cur_nodes & 1023)) {
			// The time check is relatively expensive and thus only performed every 1024 nodes
			auto time = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
			if (time > mxtime) {
				stop_search = true;
				return 0;
			}
		}

		if (!do_softnodes && cur_nodes > mx_nodes) {
			stop_search = true;
			return 0;
		} else if (do_softnodes && mx_nodes < 1e15 && cur_nodes > mx_nodes * 50) {
			stop_search = true;
			return 0;
		}
	}

	/**
	 * Mate-distance pruning
	 *
	 * If we are at `ply` plies away from the root and we know we already have a mate-in-N
	 * such that N <= ply, we can stop searching this branch since it's longer than our
	 * current best mate.
	 */
	alpha = std::max((int)alpha, -VALUE_MATE + ply);
	beta = std::min((int)beta, VALUE_MATE - ply + 1);
	if (alpha >= beta) {
		return alpha;
	}

	bool in_check = pos.checkers[pos.side];

	// Threefold or 50 move rule
	if (!root && (rp.threefold(ply, pos.zobrist_without_ep()) || pos.halfmove >= 100 || pos.insufficient_material())) {
		if (pos.halfmove >= 100 && in_check) {
			// special case: if we are in checkmate on the 50-move rule, it's actually a loss
			// must do an extra check for mate
			pzstd::vector<Move> moves;
			pos.legal_moves(moves);
			bool mate = true;
			for (Move &move : moves) {
				if (pos.is_legal(move)) {
					mate = false;
					break;
				}
			}
			if (mate) return -VALUE_MATE + ply;
		}

		return 0;
	}

	if (depth <= 0) {
		// Reached the maximum depth, perform quiescence search
		return quiesce(pos, ti, ss, alpha, beta, side, ply, pv);
	}

	bool ttpv = pv;
	bool excluded = ss->excl != NullMove;

	/**
	 * TTable Cutoffs
	 *
	 * If we have already searched this position at a sufficient depth and with the right
	 * bounds, we can use the stored evaluation to directly cut off our search.
	 *
	 * Note that we cannot do this in singular search (`ss->excl != NullMove`)
	 * because the singular search excludes a move that may be the best move in the position.
	 */
	auto tentry = ttable.probe(pos.zobrist);
	Value tteval = -VALUE_INFINITE;
	bool ttcapt = false;
	if (tentry && is_valid_score(tentry->eval))
		tteval = tt_to_score(tentry->eval, ply);
	if (!pv && tentry && is_valid_score(tteval) && tentry->depth >= depth && !excluded && (tteval <= alpha || cutnode)
		&& ((tentry->bound() == EXACT) || (tentry->bound() == LOWER_BOUND && tteval >= beta) || (tentry->bound() == UPPER_BOUND && tteval <= alpha))) {
		// cut off
		return tteval;
	}

	if (tentry) {
		ttpv |= tentry->ttpv();
		ttcapt = pos.is_capture(tentry->best_move);
	}

	/**
	 * TB Probing
	 *
	 * If tablebases are available, we can look up our position to get a perfect evaluation.
	 */
	Value syzygy_min = -VALUE_INFINITE, syzygy_max = VALUE_INFINITE;
	if (!root && !excluded && tbman.initialized && depth >= tbman.min_depth) {
		auto tb_res = tbman.probe_pos(pos);
		if (tb_res.has_value()) {
			tbhits.fetch_add(1, std::memory_order_relaxed);
			Value tb_score = 0;
			if (tb_res == 1)
				tb_score = VALUE_TB_WIN - ply;
			else if (tb_res == -1)
				tb_score = -VALUE_TB_WIN + ply;
			else
				tb_score = 0;

			TTFlag tb_bound = EXACT;
			if (tb_res == 1)
				tb_bound = LOWER_BOUND;
			else if (tb_res == -1)
				tb_bound = UPPER_BOUND;

			if (tb_bound == EXACT || (tb_bound == LOWER_BOUND && tb_score >= beta) || (tb_bound == UPPER_BOUND && tb_score <= alpha)) {
				ttable.store(pos.zobrist, score_to_tt(tb_score, ply), VALUE_NONE, depth, tb_bound, ttpv, NullMove);
				return tb_score;
			}

			if (pv && tb_bound == LOWER_BOUND) {
				alpha = std::max(alpha, tb_score);
				syzygy_min = tb_score;
			}

			if (pv && tb_bound == UPPER_BOUND) {
				syzygy_max = tb_score;
			}
		}
	}

	// Evaluate and correct evaluation
	Value cur_eval = 0;
	Value raw_eval = 0;
	Value tt_corr_eval = 0;
	Value corr_val = 0;
	if (!in_check) {
		cur_eval = tentry && is_valid_score(tentry->s_eval) ? tentry->s_eval : eval(pos, ti.am) * side;
		raw_eval = cur_eval;
		cur_eval = adjust_eval_50mr(pos, cur_eval);
		ti.thread_corrhist.apply_correction(pos, ss, ply, cur_eval);
		corr_val = abs(cur_eval - raw_eval);
		tt_corr_eval = cur_eval;
		if (tentry && is_valid_score(tteval) && abs(tteval) < VALUE_WIN && tentry->bound() != (tteval > cur_eval ? UPPER_BOUND : LOWER_BOUND))
			tt_corr_eval = tteval;
		else if (!tentry)
			ttable.store(pos.zobrist, -VALUE_INFINITE, raw_eval, 0, NONE, false, NullMove);
	}

	ss->eval = in_check ? VALUE_NONE : cur_eval; // If in check, we don't have a valid eval yet
	ss->pos = &pos;

	if (!root && !in_check && !excluded && depth < 7 && (ss - 1)->move != NullMove
		&& is_valid_score((ss - 1)->eval) && !(ss - 1)->pos->is_capture((ss - 1)->move)) {
		const int gain = -(ss - 1)->eval - cur_eval;
		const int bonus = std::clamp(eval_hist_mul() * gain, eval_hist_min(), eval_hist_max());
		ti.thread_hist.update_mainhist(*(ss - 1)->pos, (ss - 1)->move, bonus);
	}

	/**
	 * Improving flag
	 *
	 * If our position has gotten better since the last time it was our turn, we say that we are *improving*.
	 * We can use this information to modify some of our pruning techniques.
	 */
	bool improving = false;
	Value opp_worsening_rate = (ply >= 1 && !in_check && is_valid_score((ss - 1)->eval) ? (ss - 1)->eval + cur_eval : VALUE_NONE);
	if (!in_check && (ss - 2)->eval != VALUE_NONE && cur_eval > (ss - 2)->eval)
		improving = true;

	if (!root && !in_check && !excluded && depth >= 3 && (ss - 1)->reduction >= 2 && is_valid_score((ss - 1)->eval)
		&& is_valid_score(opp_worsening_rate) && opp_worsening_rate <= hindsight_ext_rate())
		/**
		 * Hindsight extensions
		 * 
		 * If we reduced a lot but realize that the opponent's position has gotten better, we can
		 * extend the search because the position is more complex than expected.
		 */
		depth++;

	if (!root && !in_check && !excluded && depth >= 2 && (ss - 1)->reduction >= 2 && is_valid_score((ss - 1)->eval)
		&& is_valid_score(opp_worsening_rate) && opp_worsening_rate >= hindsight_red_rate())
		/**
		 * Hindsight reductions
		 * 
		 * If we reduced a lot and observe that the opponent's position has gotten worse, we can
		 * reduce the search as a somewhat supplement to LMR.
		 */
		depth--;

	// Reverse futility pruning
	if (!in_check && !ttpv && depth <= 8 && !excluded && tt_corr_eval >= beta) {
		/**
		 * The idea is that if we are winning by such a large margin that we can afford to lose
		 * RFP_THRESHOLD * depth eval units per ply, we can return the current eval.
		 *
		 * The outer beta condition makes sure that we don't have a case where margin is negative
		 */
		int margin = (rfp_threshold() - improving * rfp_improving()) * depth + rfp_quad() * depth * depth / 32 - rfp_cutnode() * cutnode + corr_val * rfp_corr() / 1024;
		if (tt_corr_eval >= beta + margin)
			return ((int)tt_corr_eval + beta) / 2;
	}

	// Null-move pruning
	int npieces = arch::popcnt(pos.piece_boards[OCC(pos.side)]);
	int npawns_and_kings = arch::popcnt((pos.piece_boards[PAWN] | pos.piece_boards[KING]) & pos.piece_boards[OCC(pos.side)]);
	if (cutnode && !in_check && !ti.nmp_disable && npieces != npawns_and_kings && cur_eval >= beta && cur_eval >= beta + nmp_margin() - nmp_depth() * depth && depth >= 2 && !excluded) { // Avoid NMP in pawn endgames
		/**
		 * This works off the *null-move observation*.
		 *
		 * The general idea is that a null move will almost always be worse than the best move
		 * in a given position. So, if we can play a suboptimal move (in this case the null move)
		 * and still be winning, we were probably winning in the first place.
		 *
		 * The only issue with this approach is that it will fail in Zugzwang positions. There's
		 * really no good way of preventing this except for disabling NMP in positions where there
		 * are probably Zugzwangs (e.g. endgames).
		 */
		ss->cont_hist = &ti.thread_hist.cont_hist[pos.side][0][0];
		ss->corr_hist = &ti.thread_corrhist.corrhist_cont[pos.side][0][0];

		Position pos_after = pos;
		pos_after.make_move(NullMove);
		rp.push_hash(pos_after.zobrist_without_ep());

		// Perform a reduced-depth search
		Value r = 7 + depth / 3;
		Value null_score = -negamax<false>(pos_after, ti, ss + 1, depth - r, -beta, -beta + 1, -side, !cutnode, ply + 1);

		rp.pop_hash();
		ss->cont_hist = nullptr;
		ss->corr_hist = nullptr;

		if (null_score >= beta) {
			/**
			 * Although many implementations cutoff directly here, we instead do a verification search
			 * in order to prevent NMP causing us to miss tactics. Basically, we do a normal search with
			 * reduced depth and NMP disabled. If that search also fails high, we can be more certain that the position
			 * is actually winning.
			 */
			if (abs(null_score) >= VALUE_WIN)
				null_score = beta; // Prevent false mates

			if (depth <= 12)
				return null_score; // Direct cutoff for low depths

			ti.nmp_disable = true;
			Value score = negamax<false>(pos, ti, ss, depth - r, beta - 1, beta, side, false, ply);
			ti.nmp_disable = false;
			if (score >= beta)
				return null_score;
		}
	}

	// Razoring
	if (!excluded && !pv && !in_check && depth <= 8 && tt_corr_eval + razor_margin() * depth < alpha && (!tentry || ttcapt) && abs(alpha) < 2000) {
		/**
		 * If we are losing by a lot, check w/ qsearch to see if we could possibly improve.
		 * If not, we can prune the search.
		 */
		Value razor_score = quiesce(pos, ti, ss, alpha, alpha + 1, side, ply, 0);
		if (razor_score <= alpha)
			return razor_score;
	}

	// Probcut
	if (!pv && !in_check && depth >= 7 && !excluded && abs(beta) < VALUE_WIN && !(tentry && is_valid_score(tteval) && tteval < beta + probcut_margin())) {
		/**
		 * ProbCut
		 *
		 * Before running search, we generate moves that we think are good and
		 * search them with a reduced depth and a higher beta. If one of them fails
		 * high, we assume that the node will fail high at full depth as well.
		 *
		 * Note that if we have strong evidence that ProbCut will fail (e.g. from the TT),
		 * we skip ProbCut to save time.
		 *
		 * In the body of the ProbCut loop, we first run a QSearch to figure out whether
		 * or not the move could cut. If the QSearch doesn't fail high, we skip the move
		 * in order to save effort.
		 */
		MovePicker pcpicker(pos, &ti.thread_hist, tentry);
		Move pc_move = NullMove;
		int pc_depth = depth - 5;
		Value pc_beta = beta + probcut_margin();
		while ((pc_move = pcpicker.next()) != NullMove) {
			if (pc_move == ss->excl || !pos.is_legal(pc_move))
				continue;

			ss->move = pc_move;
			ss->captured = (PieceType)(pos.mailbox[pc_move.dst()] & 7);
			ss->piece = (PieceType)(pos.mailbox[pc_move.src()] & 7);
			ss->cont_hist = &ti.thread_hist.cont_hist[pos.side][pos.mailbox[pc_move.src()] & 7][pc_move.dst()];
			ss->corr_hist = &ti.thread_corrhist.corrhist_cont[pos.side][pos.mailbox[pc_move.src()] & 7][pc_move.dst()];

			Position pos_after = pos;
			pos_after.make_move(pc_move, &ttable);

			rp.push_hash(pos_after.zobrist_without_ep());
			ti.am.make_move(pos, pc_move, pos_after);

			Value score = -quiesce(pos_after, ti, ss + 1, -pc_beta, -pc_beta + 1, -side, ply + 1);

			if (score >= pc_beta)
				score = -negamax<false>(pos_after, ti, ss + 1, pc_depth, -pc_beta, -pc_beta + 1, -side, !cutnode, ply + 1);

			ti.am.pop_move();
			rp.pop_hash();

			ss->move = NullMove;
			ss->captured = NO_PIECETYPE;
			ss->piece = NO_PIECETYPE;
			ss->cont_hist = nullptr;
			ss->corr_hist = nullptr;

			if (stop_search)
				return 0;

			if (score >= pc_beta) {
				ttable.store(pos.zobrist, score_to_tt(score, ply), raw_eval, pc_depth + 1, LOWER_BOUND, false, pc_move);
				return score;
			}
		}
	}

	Value best = -VALUE_INFINITE;

	MovePicker mp(pos, ss, ply, &ti.thread_hist, tentry);

	// Internal iterative reductions
	if ((pv || cutnode) && depth > 4 && !(tentry && tentry->best_move != NullMove)) {
		/**
		 * In positions where we are in a node where we'd expect a TT move (i.e. PV/cutnode) and
		 * we don't have one, it's likely that the position is not good enough to warrant a TT move.
		 * Thus, we can reduce the depth of the search slightly.
		 */
		depth--;
	}

	Move best_move = NullMove;

	int alpha_raise = 0;
	TTFlag flag = UPPER_BOUND;

	pzstd::vector<Move> quiets, captures;

	Move move = NullMove;
	int i = 0;

	uint64_t prev_nodes = cur_nodes;

	(ss + 1)->cutoffcnt = 0;

	while ((move = mp.next()) != NullMove) {
		if (move == ss->excl || !pos.is_legal(move))
			continue;

		if (root && !tb_moves.empty() && !tb_moves.count(move.data))
			continue; // If the current move isn't included in the viable TB moves, skip
		
		if (root && !searchmoves.empty() && !searchmoves.count(move.data))
			continue; // If the current move isn't included in the searchmoves, skip

		bool capt = pos.is_capture(move);
		bool promo = (move.type() == PROMOTION);
		bool quiet = !capt && !promo;

		int extension = 0;

		if (!root && !excluded && depth >= 7 + ttpv && tentry && is_valid_score(tteval) && move == tentry->best_move && tentry->depth >= depth - 3 && tentry->bound() != UPPER_BOUND) {
			/**
			 * Singular extensions
			 *
			 * If we are in a node where one move is significantly better than all other moves, we can
			 * extend that move (i.e. search it deeper) because it is probably very important.
			 *
			 * We do this by excluding the move we believe is superior, then running a reduced-depth search
			 * to verify if the position indeed is far worse without that move. If it is, we extend the move.
			 *
			 * We can also extend more if the position without the move is *very* bad.
			 */
			ss->excl = move;
			Value singular_beta = tteval - se_base() * depth / 32;
			Value singular_score = negamax<false>(pos, ti, ss, (depth - 1) / 2, singular_beta - 1, singular_beta, side, cutnode, ply);
			ss->excl = NullMove; // Reset exclusion move

			if (singular_score < singular_beta) {
				extension++;

				int dext_margin = dext_base() + dext_capt() * capt + dext_pv() * pv;
				if (singular_score <= singular_beta - dext_margin)
					extension++;

				int text_margin = text_base() + text_capt() * capt;
				if (!pv && singular_score <= singular_beta - text_margin)
					extension++;
			} else if (singular_score >= beta)
				/**
				 * Multicut
				 *
				 * If the search even without the expected best move still fails
				 * high, we can almost certainly conclude that there are multiple
				 * moves that are very good and that it will cut off.
				 */
				return singular_score;
			else if (tteval >= beta) {
				/**
				 * Negative extensions
				 *
				 * singular_beta <= singular_score < beta && tteval >= beta
				 *
				 * The TT suggested the evaluation is actually good enough to cause a beta cutoff,
				 * but even after banning the move the position is still good. We can deprioritize
				 * the TT move slightly, in favor of hopefully finding a better move.
				 */
				extension -= 3;
			} else if (cutnode) {
				/**
				 * singular_beta <= singular_score < beta && tteval < beta && cutnode
				 *
				 * The TT suggests a non-cutoff, but we expect a cutoff to occur. We also know that
				 * the move isn't singular, so we can reduce the depth slightly in favor of other moves.
				 */
				extension -= 2;
			}
		} else if (!root && !excluded && cutnode && depth >= 10 && tentry && is_valid_score(tteval) && tteval >= beta && tentry->bound() != UPPER_BOUND) {
			/**
			 * Other cutnode negative extensions
			 *
			 * One of the singular extension conditions was not met, meaning that most likely there is no
			 * TT move or the TT depth is too low. If we are expect a cutoff and the TT supports this
			 * (even with low depth), reduce the depth of all moves to favour a cutoff.
			 */
			extension--;
		}

		int r = 0;
		if (quiet)
			r = lmr_a() + logtable[i][depth] * lmr_b();
		else
			r = lmr_a_capt() + logtable[i][depth] * lmr_b_capt();

		int hist = capt ? ti.thread_hist.get_capthist(pos, move) : ti.thread_hist.get_history(pos, move, ply, ss);
		if (!root && best > -VALUE_WIN) {
			int lmrdepth = std::clamp(depth - 1 - r / 1024, 1, MAX_PLY);
			if (quiet && i >= (3 + depth * depth) / (2 - improving)) {
				/**
				 * Late Move Pruning
				 *
				 * Moves that are ordered far near the back probably aren't very good, so we can
				 * directly skip them.
				 */
				mp.skip_quiets();
				continue;
			}

			Value futility = cur_eval + fp_const() + fp_depth() * lmrdepth + hist / fp_hist();
			if (!in_check && !capt && !promo && lmrdepth <= 5 && futility <= alpha) {
				/**
				 * Futility pruning
				 *
				 * If we are losing by a lot, and this move is unlikely to improve our position,
				 * skip searching it along with all quiet moves.
				 */
				mp.skip_quiets();
				continue;
			}

			if (!in_check && !capt && !promo && depth <= 5) {
				/**
				 * History pruning
				 *
				 * Skip moves with very bad history scores
				 * Depth condition is necessary to avoid overflow
				 */
				if (hist < -history_margin() * depth)
					break;
			}

			{
				/**
				 * PVS SEE Pruning
				 *
				 * Skip searching moves with bad SEE scores
				 */
				const int see_threshold = capt ? -see_quad() * depth * depth : -see_lin() * depth - hist / see_hist();
				bool see = pos.see(move, see_threshold);
				if (!see)
					continue;
			}
		}

		ss->move = move;
		ss->captured = (PieceType)(pos.mailbox[move.dst()] & 7);
		ss->piece = (PieceType)(pos.mailbox[move.src()] & 7);
		ss->cont_hist = &ti.thread_hist.cont_hist[pos.side][pos.mailbox[move.src()] & 7][move.dst()];
		ss->corr_hist = &ti.thread_corrhist.corrhist_cont[pos.side][pos.mailbox[move.src()] & 7][move.dst()];

		Position pos_after = pos;
		pos_after.make_move(move, &ttable);

		rp.push_hash(pos_after.zobrist_without_ep());
		ti.am.make_move(pos, move, pos_after);

		int newdepth = depth - 1 + extension;

		/**
		 * PV Search (principal variation)
		 *
		 * Assuming our move ordering is good, there probably won't be any moves past
		 * the first one that are better than that first move. So, we run a reduced-depth
		 * null-window search on later moves (a much shorter search) to ensure that they
		 * are bad moves.
		 *
		 * However, if the move turns out to be better than expected, we run a full-window
		 * full-depth re-search. This, however, doesn't happen often enough to slow down
		 * the search.
		 */
		Value score;
		if (depth >= 2 && i >= 1 + 2 * root) {
			// Case 1: Late moves in nodes
			r -= lmr_pv() * pv; // Reduce less in PV nodes
			r += lmr_cutoffcnt() * ((ss + 1)->cutoffcnt > 2);
			r -= lmr_ttpv() * ttpv;

			if (move == ss->killer) {
				r -= lmr_killer();
			}

			if (cutnode) {
				r += lmr_cutnode();
				if (!tentry || tentry->best_move == NullMove)
					r += lmr_cutnode_nott();
			}

			r += lmr_ttcapt() * ttcapt;

			if (ttpv && is_valid_score(tteval) && tteval <= alpha)
				r += lmr_ttpv_alpha();

			r -= corr_val * lmr_corr() / 128;

			if (!capt && !promo)
				r -= hist * lmr_hist() / 128;
			else if (capt)
				r -= hist * lmr_capt_hist() / 128;

			int searched_depth = std::clamp(newdepth - r / 1024, 1, newdepth + 1);

			ss->reduction = newdepth - searched_depth;
			score = -negamax<false>(pos_after, ti, ss + 1, searched_depth, -alpha - 1, -alpha, -side, true, ply + 1);
			ss->reduction = 0;

			if (score > alpha) {
				// LMR search failed, re-search full depth
				bool do_deeper = score > beta + dodeeper_margin();
				bool do_shallower = !do_deeper && newdepth > 1 && score < best + newdepth + doshallower_margin();
				newdepth += do_deeper;
				newdepth -= do_shallower;

				if (searched_depth < newdepth) {
					score = -negamax<false>(pos_after, ti, ss + 1, newdepth, -alpha - 1, -alpha, -side, !cutnode, ply + 1);

					if (!capt && !promo && (score <= alpha || score >= beta) && !stop_search) {
						const int bonus = score >= beta ? hist_bonus(newdepth, postlmr_quad(), postlmr_lin(), postlmr_const()) : -hist_bonus(newdepth, postlmr_quad(), postlmr_lin(), postlmr_const());
						ti.thread_hist.update_conthist(pos, move, ply, ss, bonus);
					}
				}
			}
		} else if (!pv || i > 0) {
			// Case 2: Early moves in nodes
			score = -negamax<false>(pos_after, ti, ss + 1, newdepth, -alpha - 1, -alpha, -side, !cutnode, ply + 1);
		}
		if (pv && (i == 0 || score > alpha)) {
			// Case 3: First PV node move or re-search
			if (tentry && move == tentry->best_move && tentry->depth > 1)
				newdepth = std::max((int)newdepth, 1); // Make sure we don't enter QS if we have an available TT move
			score = -negamax<true>(pos_after, ti, ss + 1, newdepth, -beta, -alpha, -side, false, ply + 1);
		}

		ti.am.pop_move();
		rp.pop_hash();

		ss->move = NullMove;
		ss->captured = NO_PIECETYPE;
		ss->piece = NO_PIECETYPE;
		ss->cont_hist = nullptr;
		ss->corr_hist = nullptr;

		if (stop_search)
			return 0;

		if (root) {
			cur_nodes = nodes[ti.id].get();
			nodecnt[move.src()][move.dst()].fetch_add(cur_nodes - prev_nodes, std::memory_order_relaxed);
			prev_nodes = cur_nodes;
		}

		if (score <= alpha) {
			if (capt)
				captures.push_back(move);
			else
				quiets.push_back(move);
		}

		if (score > best) {
			if (score > alpha) {
				best_move = move;
				alpha = score;
				alpha_raise++;
				flag = EXACT;
				if (score < beta) {
					ti.pvtable[ply][0] = move;
					ti.pvlen[ply] = ti.pvlen[ply + 1] + 1;
					for (int j = 0; j < ti.pvlen[ply + 1]; j++) {
						ti.pvtable[ply][j + 1] = ti.pvtable[ply + 1][j];
					}
				}
			}
			best = score;
		}

		if (score >= beta) {
			ss->cutoffcnt++;
			flag = LOWER_BOUND;
			if (abs(score) < VALUE_WIN && abs(alpha) < VALUE_WIN) {
				// note that best and score are functionally equivalent here; best is just what's returned + stored to TT
				best = (score * depth + beta) / (depth + 1); // wtf?????
			}
			best = std::clamp(best, syzygy_min, syzygy_max);
			if (ss->killer != move) {
				ss->killer = move; // Update killer move
			}
			int hist_depth = depth + (score >= beta + hist_large_margin());
			const int bonus = hist_bonus(hist_depth, hist_quad(), hist_lin(), hist_const());
			if (!capt) { // Not a capture
				ti.thread_hist.update_history(pos, move, ply, ss, bonus);
				for (auto &qmove : quiets) {
					ti.thread_hist.update_history(pos, qmove, ply, ss, -bonus); // Penalize quiet moves
				}
			} else { // Capture
				ti.thread_hist.update_capthist(pos, move, bonus);
			}
			for (auto &cmove : captures) {
				ti.thread_hist.update_capthist(pos, cmove, -bonus);
			}
			break;
		}

		i++;
	}

	// Stalemate detection
	// Second condition necessary for positions where one side is boxed in and can't move, but we can't mate
	// e.g. 8/8/8/8/ppp1p3/krp1p2K/nbp1p3/nqrbN3 b - - 1 6
	if (best == -VALUE_MATE || best == -VALUE_INFINITE) {
		// If our engine thinks we are mated but we are not in check, we are stalemated
		if (excluded)
			return alpha;
		else if (in_check)
			return -VALUE_MATE + ply;
		else
			return 0;
	}

	best = std::clamp(best, syzygy_min, syzygy_max);

	bool best_iscapture = pos.is_capture(best_move);
	bool best_ispromo = (best_move.type() == PROMOTION);
	if (!excluded && !in_check && !(best_move != NullMove && (best_iscapture || best_ispromo)) && !(flag == UPPER_BOUND && best >= cur_eval) && !(flag == LOWER_BOUND && best <= cur_eval)) {
		// Best move is a quiet move, update Corrhist
		int bonus = (best - cur_eval) * depth / 8;
		ti.thread_corrhist.update_corrhist(pos, ss, ply, bonus);
	}

	if (!excluded) {
		Move tt_move = best_move != NullMove ? best_move : tentry ? tentry->best_move
																  : NullMove;
		ttable.store(pos.zobrist, score_to_tt(best, ply), raw_eval, depth, flag, ttpv, tt_move);
	}

	return best;
}

void iterativedeepening(Position &pos, ThreadInfo &ti, int depth, ThreadInfo *tis, std::barrier<> &finish_barrier) {
	for (int i = 0; i < 64; i++) {
		for (int j = 0; j < 64; j++) {
			for (int k = 0; k < 2; k++) {
				for (int l = 0; l < 2; l++) {
					ti.thread_hist.history[0][i][j][k][l] = ti.thread_hist.history[0][i][j][k][l] * 3 / 4;
					ti.thread_hist.history[1][i][j][k][l] = ti.thread_hist.history[1][i][j][k][l] * 3 / 4;
				}
			}
		}
	}

	depth = std::min(depth, MAX_PLY - 1);

	Value static_eval = eval(pos, ti.am) * (pos.side ? -1 : 1);
	static_eval = adjust_eval_50mr(pos, static_eval);
	int consec_move = 0;

	Move best_move = NullMove;
	Value eval = -VALUE_INFINITE;
	for (int d = 1; d <= depth; d++) {
		int alpha = -VALUE_INFINITE, beta = VALUE_INFINITE;
		int window_sz = asp_window();

		if (eval != -VALUE_INFINITE && d >= 4) {
			/**
			 * Aspiration windows work by searching a small window around the expected value
			 * of the position. By having a smaller window, our search runs faster.
			 *
			 * If we fail either high or low out of this window, we gradually expand the
			 * window size, eventually getting to a full-width search.
			 */
			alpha = eval - window_sz;
			beta = eval + window_sz;
		}

		auto result = negamax<true, true>(pos, ti, ti.ss, d, alpha, beta, pos.side ? -1 : 1, false, 0);
		int asp_depth = d;

		// Gradually expand the window if we fail high or low
		while ((result >= beta || result <= alpha) && !stop_search) {
			if (result >= beta) {
				// Fail high - expand upper bound
				alpha = (alpha + beta) / 2;
				beta = eval + window_sz * 2;
				asp_depth = std::max(asp_depth - 1, d - 3);
			}
			if (result <= alpha) {
				// Fail low - expand lower bound
				alpha = eval - window_sz * 2;
			}
			if (window_sz >= VALUE_INFINITE / 4) { // give up, just use full window
				alpha = -VALUE_INFINITE;
				beta = VALUE_INFINITE;
			}
			alpha = std::clamp(alpha, -VALUE_INFINITE, (int)VALUE_INFINITE);
			beta = std::clamp(beta, -VALUE_INFINITE, (int)VALUE_INFINITE);
			window_sz *= 2;
			result = negamax<true, true>(pos, ti, ti.ss, asp_depth, alpha, beta, pos.side ? -1 : 1, false, 0);
		}
		if (stop_search)
			break;

		ti.eval = eval = result;
		Move mv = ti.pvtable[0][0];
		ti.maxdepth = d;

		// copy pv
		for (int ply = 0; ply < ti.pvlen[0]; ply++) {
			ti.last_finished_pv[ply] = ti.pvtable[0][ply];
		}
		ti.last_finished_pv[ti.pvlen[0]] = NullMove;

		if (mv == best_move) {
			consec_move++;
		} else {
			consec_move = 1;
		}

		best_move = mv;

		if (ti.is_main) {
			// We must calculate best move nodes and total nodes at around the same time
			// so that node counts don't change in between due to race conditions
			// This is a really crude way of doing it (todo change later)
			uint64_t bm_nodes = nodecnt[best_move.src()][best_move.dst()];
			uint64_t tot_nodes = 0;
			for (int t = 0; t < num_threads; t++) {
				tot_nodes += nodes[t].get();
			}

			// UCI output from main thread only
			auto time_elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
			last_line.str("");

			last_line << "info depth " << d << " seldepth " << ti.seldepth << " score " << score_to_uci(eval);

			if (show_wdl) {
				auto [w, dr, l] = score_to_wdl(pos, eval);
				last_line << " wdl " << w << ' ' << dr << ' ' << l;
			}

			last_line << " time " << time_elapsed << " nodes " << tot_nodes << " nps " << (time_elapsed ? (tot_nodes * 1000 / time_elapsed) : tot_nodes);

			// Hashfull is expensive to compute, so only compute it after a certain amount of time has passed
			if (time_elapsed >= 500)
				last_line << " hashfull " << (int)(get_ttable_sz() * 1000);

			last_line << " tbhits " << tbhits.load(std::memory_order_relaxed) << " pv";

			for (int ply = 0; ply < ti.pvlen[0]; ply++) {
				last_line << " " << ti.pvtable[0][ply].to_string();
			}
			if (!minimal)
				std::cout << last_line.str() << std::endl;

			// only do time management on main thread
			int soft_limit = remtime * (tm_soft_rem() / 100.0) + inc * (tm_soft_inc() / 100.0);

			double soft_mul = 1.0;
			if (d >= 6) {
				double bm_stability = bm_base() / 100.0 - bm_mul() / 100.0 * consec_move;
				bm_stability = std::clamp(bm_stability, 0.8, 1.8);
				soft_mul *= bm_stability;
			}

			double node_adjustment = node_base() / 100.0 - (node_mul() / 100.0) * (bm_nodes / (double)tot_nodes);
			soft_mul *= node_adjustment;

			if (time_elapsed > soft_limit * soft_mul || tot_nodes >= mx_nodes) {
				// We probably won't be able to complete the next ID loop
				stop_search = true;
				break;
			}
		}
	}

	if (ti.is_main)
		stop_search = true;

	finish_barrier.arrive_and_wait();

	if (ti.is_main) {
		if (num_threads > 1) {
			// do thread voting here to get the real best move
			// (score - min_score + offset) * depth
			int min_score = VALUE_INFINITE;
			for (int t = 0; t < num_threads; t++) {
				min_score = std::min(min_score, (int)tis[t].eval);
			}

			std::unordered_map<uint16_t, int64_t> move_scores;
			move_scores.reserve(64);
			for (int t = 0; t < num_threads; t++) {
				if (tis[t].last_finished_pv[0] == NullMove)
					continue;
				int score = tis[t].thread_score(min_score);
				move_scores[tis[t].last_finished_pv[0].data] += score;
			}

			int64_t best_score = -1;
			for (auto &[move, score] : move_scores) {
				if (score > best_score) {
					best_score = score;
					best_move = Move(move);
				}
			}

			int best_thread = 0;
			best_score = -1;
			// pick thread w/ best move and highest score
			for (int t = 0; t < num_threads; t++) {
				if (tis[t].last_finished_pv[0] == best_move) {
					int score = tis[t].thread_score(min_score);
					if (score > best_score) {
						best_score = score;
						best_thread = t;
					}
				}
			}

			uint64_t tot_nodes = 0;
			for (int t = 0; t < num_threads; t++) {
				tot_nodes += nodes[t].get();
			}

			// update the info line to reflect the best thread
			ThreadInfo &best_ti = tis[best_thread];
			last_line.str("");
			last_line << "info depth " << best_ti.maxdepth << " seldepth " << best_ti.seldepth << " score " << score_to_uci(best_ti.eval);

			if (show_wdl) {
				auto [w, dr, l] = score_to_wdl(pos, best_ti.eval);
				last_line << " wdl " << w << ' ' << dr << ' ' << l;
			}

			auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();

			last_line << " time " << elapsed << " nodes " << tot_nodes << " nps " << (elapsed ? (tot_nodes * 1000 / elapsed) : tot_nodes);

			if (elapsed >= 500)
				last_line << " hashfull " << (int)(get_ttable_sz() * 1000);

			last_line << " tbhits " << tbhits.load(std::memory_order_relaxed) << " pv";

			for (int ply = 0; best_ti.last_finished_pv[ply] != NullMove; ply++) {
				last_line << " " << best_ti.last_finished_pv[ply].to_string();
			}

			std::cout << last_line.str() << std::endl;
		} else if (minimal)
			std::cout << last_line.str() << std::endl;
		std::cout << "bestmove " << best_move.to_string() << std::endl;
	}
}

void prepare_search(int64_t time, int64_t inc, int64_t movetime, int64_t maxnodes, bool quiet, uint16_t num) {
	for (int i = 0; i < 64; i++)
		for (int j = 0; j < 64; j++)
			nodecnt[i][j] = 0;

	mxtime = std::min((double)movetime, std::min((double)time, time * (tm_hard_rem() / 100.0) + inc * (tm_hard_inc() / 100.0)));
	remtime = time;
	::inc = inc;
	mx_nodes = maxnodes;
	start = std::chrono::steady_clock::now();
	stop_search = false;
	minimal = quiet;
	num_threads = num;
	tbhits.store(0, std::memory_order_relaxed);
}


void clear_search_vars(ThreadInfo &ti) {
	memset(&ti.thread_hist, 0, sizeof(History));
	memset(&ti.thread_corrhist, 0, sizeof(Corrhist));
	for (int i = -8; i < MAX_PLY + 8; i++) {
		ti.ss[i] = SSEntry();
	}
}
