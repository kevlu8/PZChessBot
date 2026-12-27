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
float lmr_factor[250][MAX_PLY+8];

__attribute__((constructor(104))) void init_lmr() {
	for (int i = 1; i < 250; i++) {
		for (int d = 1; d <= MAX_PLY; d++) {
			lmr_factor[i][d] = log(i) * log(d);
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
	return std::min(1896, quad * depth * depth / 32 + lin * depth + const_val);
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
template<bool pv>
Value quiesce(Position &pos, ThreadInfo &ti, SSEntry *ss, Value alpha, Value beta, int ply) {
	if (ply >= MAX_PLY)
		return 0;

	if (stop_search) return 0;

	nodes[ti.id]++;

	if (ti.is_main) {
		if (nodes[ti.id].get() >= mx_nodes) {
			stop_search = true;
			return 0;
		} else if ((nodes[ti.id].get() & 2047) == 0) {
			auto elapsed = std::chrono::steady_clock::now() - start;
			if (elapsed > std::chrono::milliseconds(mxtime)) {
				stop_search = true;
			}
		}
	}

	bool in_check = pos.checkers[pos.side];

	auto tt_entry = ttable.probe(pos.zobrist);
	Move tt_move = NullMove;
	bool tthit = tt_entry.has_value();
	if (tthit) {
		tt_move = tt_entry->best_move;
		if (!pv && is_valid_score(tt_entry->eval)) {
			Value tt_eval = tt_to_score(tt_entry->eval, ply);
			if (tt_entry->bound() == EXACT) {
				return tt_eval;
			} else if (tt_entry->bound() == LOWER_BOUND) {
				if (tt_eval >= beta) return tt_eval;
			} else if (tt_entry->bound() == UPPER_BOUND) {
				if (tt_eval <= alpha) return tt_eval;
			}
		}
	}

	Value stand_pat = -VALUE_INFINITE;
	Value raw_eval = -VALUE_INFINITE;
	if (!in_check) {
		if (tthit && is_valid_score(tt_entry->s_eval)) {
			raw_eval = tt_entry->s_eval;
		} else {
			raw_eval = eval(pos, ti.am);
			ttable.store(pos.zobrist, VALUE_NONE, raw_eval, 0, NONE, false, tt_move);
		}
		stand_pat = raw_eval;
		ti.thread_corrhist.apply_correction(pos, ss, ply, stand_pat);
	}

	if (stand_pat >= beta) return stand_pat;
	if (stand_pat > alpha) alpha = stand_pat;

	Value best_score = stand_pat;
	Move best_move = NullMove;

	TTFlag flag = UPPER_BOUND;

	MovePicker mp(pos, !in_check, &ti.thread_hist, ply, ss);
	for (Move m = mp.next(); m != NullMove; m = mp.next()) {
		if (!pos.is_legal(m))
			continue;

		// QS SEE pruning
		if (best_score > -VALUE_INFINITE && !pos.see(m, qs_see()))
			continue;

		mp.skip_quiets();

		ss->cont_hist = &ti.thread_hist.cont_hist[pos.side][pos.mailbox[m.src()] & 7][m.dst()];
		ss->corr_hist = &ti.thread_corrhist.corrhist_cont[pos.side][pos.mailbox[m.src()] & 7][m.dst()];

		Position pos_after = pos;
		pos_after.make_move(m);

		arch::prefetch(&ttable.TT[pos_after.zobrist & (ttable.TT_SIZE - 1)]);

		ti.am.make_move(pos, m, pos_after);
		ti.rp.push_hash(pos_after.zobrist_without_ep());

		Value score = -quiesce<pv>(pos_after, ti, ss + 1, -beta, -alpha, ply + 1);

		ti.rp.pop_hash();
		ti.am.pop_move();

		ss->corr_hist = nullptr;
		ss->cont_hist = nullptr;

		if (stop_search) return 0;

		if (score > best_score) {
			best_score = score;
			if (score > alpha) {
				flag = EXACT;
				alpha = score;
				best_move = m;
			}
		}

		if (score >= beta) {
			flag = LOWER_BOUND;
			break;
		}
	}

	if (best_score == -VALUE_INFINITE) {
		if (in_check) return -VALUE_MATE + ply;
		else return 0;
	}

	ttable.store(pos.zobrist, score_to_tt(best_score, ply), raw_eval, 0, flag, false, best_move);

	return best_score;
}

template<bool pv, bool root=false>
Value negamax(Position &pos, ThreadInfo &ti, SSEntry *ss, int depth, Value alpha = -VALUE_INFINITE, Value beta = VALUE_INFINITE, int ply = 0, bool cutnode = false) {
	if (ply >= MAX_PLY)
		return 0;

	// draw detection
	if (!root && (pos.halfmove >= 100 || pos.insufficient_material() || ti.rp.threefold(ply, pos.zobrist_without_ep()))) {
		if (pos.halfmove >= 100 && pos.checkers[pos.side]) {
			// check that we are not mated as mate on the 50-move rule is still considered mate
			pzstd::vector<Move> moves;
			pos.legal_moves(moves);
			for (Move m : moves) {
				if (pos.is_legal(m))
					return 0; // legal move exists so not mate
			}
			return -VALUE_MATE + ply;
		}
		return 0;
	}

	if (depth <= 0)
		return quiesce<pv>(pos, ti, ss, alpha, beta, ply);

	// check time management
	if (stop_search) return 0;

	nodes[ti.id]++;

	if (ti.is_main) {
		if (nodes[ti.id].get() >= mx_nodes) {
			stop_search = true;
			return 0;
		} else if ((nodes[ti.id].get() & 2047) == 0) {
			auto elapsed = std::chrono::steady_clock::now() - start;
			if (elapsed > std::chrono::milliseconds(mxtime)) {
				stop_search = true;
			}
		}
	}

	bool in_check = pos.checkers[pos.side];
	bool excl = ss->excl != NullMove;

	auto tt_entry = ttable.probe(pos.zobrist);
	Move tt_move = NullMove;
	bool tthit = tt_entry.has_value();
	Value tt_eval = -VALUE_INFINITE;
	if (tthit) {
		tt_move = tt_entry->best_move;
		if (is_valid_score(tt_entry->eval))
			tt_eval = tt_to_score(tt_entry->eval, ply);

		// TT Cutoffs
		if (!excl && !pv && tt_entry->depth >= depth && is_valid_score(tt_eval)) {
			if (tt_entry->bound() == EXACT) {
				return tt_eval;
			} else if (tt_entry->bound() == LOWER_BOUND) {
				if (tt_eval >= beta) return tt_eval;
			} else if (tt_entry->bound() == UPPER_BOUND) {
				if (tt_eval <= alpha) return tt_eval;
			}
		}
	}

	Value cur_eval = -VALUE_INFINITE, raw_eval = -VALUE_INFINITE;
	if (!in_check) {
		if (tthit && is_valid_score(tt_entry->s_eval)) {
			raw_eval = tt_entry->s_eval;
		} else {
			raw_eval = eval(pos, ti.am);
			ttable.store(pos.zobrist, VALUE_NONE, raw_eval, 0, NONE, false, tt_move);
		}
		cur_eval = raw_eval;
		ti.thread_corrhist.apply_correction(pos, ss, ply, cur_eval);
	}

	ss->eval = cur_eval;

	bool improving = false;
	if (!in_check && is_valid_score((ss - 2)->eval) && cur_eval > (ss - 2)->eval)
		improving = true;

	if (pv && depth >= 7 && tt_move == NullMove) {
		/**
		 * Internal iterative reductions
		 */
		depth--;
	}

	if (!pv && !excl && !in_check && depth <= 7) {
		/**
		 * Reverse futility pruning
		 */
		int margin = (rfp_margin() - rfp_improving() * improving) * depth;
		if (cur_eval - margin >= beta)
			return cur_eval;
	}

	int np = arch::popcnt(pos.piece_boards[OCC(pos.side)]), nkp = arch::popcnt(pos.piece_boards[PAWN] & pos.piece_boards[OCC(pos.side)]);
	if (!pv && !excl && !in_check && depth >= 2 && cur_eval >= beta && np != nkp + 1) {
		/**
		 * Null-move pruning
		 */
		Position pos_after = pos;
		pos_after.make_move(NullMove);

		arch::prefetch(&ttable.TT[pos_after.zobrist & (ttable.TT_SIZE - 1)]);

		ss->cont_hist = &ti.thread_hist.cont_hist[pos.side][PAWN][SQ_A1];
		ss->corr_hist = &ti.thread_corrhist.corrhist_cont[pos.side][PAWN][SQ_A1];

		int r = 5;
		Value null_score = -negamax<false>(pos_after, ti, ss + 1, depth - 1 - r, -beta, -beta + 1, ply + 1, false);

		ss->corr_hist = nullptr;
		ss->cont_hist = nullptr;

		if (null_score >= beta) {
			return null_score;
		}
	}

	if (!pv && !excl && !in_check && depth <= 7 && cur_eval + razor_margin() * depth <= alpha) {
		/**
		 * Razoring
		 */
		Value score = quiesce<false>(pos, ti, ss, alpha, alpha + 1, ply);
		if (score <= alpha)
			return score;
	}

	int move_index = 0;
	TTFlag flag = UPPER_BOUND;
	
	Value best_score = -VALUE_INFINITE;
	Move best_move = NullMove;

	pzstd::vector<Move> quiets, noisies;

	MovePicker mp(pos, tt_move, &ti.thread_hist, ply, ss);
	for (Move m = mp.next(); m != NullMove; m = mp.next()) {
		if (!pos.is_legal(m))
			continue;

		if (m == ss->excl)
			continue;

		bool capt = pos.is_capture(m), promo = m.type() == PROMOTION;
		bool quiet = !capt && !promo;

		int extension = 0;
		if (!excl && tthit && m == tt_move && depth >= 7 && tt_entry->depth >= depth - 3 && tt_entry->bound() != UPPER_BOUND
			&& is_valid_score(tt_eval)) {
			/**
			 * Singular extensions
			 */
			Value s_beta = tt_eval - se_margin() * depth / 32;
			
			ss->excl = m;
			Value s_score = negamax<false>(pos, ti, ss, depth / 2, s_beta - 1, s_beta, ply);
			ss->excl = NullMove;

			if (s_score < s_beta) {
				extension = 1;

				// Double extension
				int dext_margin = dext_base() + dext_capt() * (!quiet) + dext_pv() * pv;
				if (s_score < s_beta - dext_margin)
					extension = 2;
			} else if (s_score >= beta) {

			} else if (tt_eval >= beta) {
				extension = -1;
			} else if (cutnode) {
				extension = -1;
			}
		}

		int hist = quiet ? ti.thread_hist.get_history(pos, m, ply, ss) : ti.thread_hist.get_capthist(pos, m);
		if (!root && best_score > -VALUE_INFINITE) {
			// Move-loop pruning

			// Late move pruning
			if (quiet && move_index >= (3 + 2 * depth * depth) / (2 - improving)) {
				mp.skip_quiets();
				continue;
			}

			// History pruning
			if (quiet && depth <= 8 && hist < -hp_margin() * depth) {
				mp.skip_quiets();
				continue;
			}

			// Futility pruning
			Value futility = cur_eval + fut_base() + fut_mul() * depth;
			if (quiet && !in_check && depth <= 8 && futility <= alpha) {
				mp.skip_quiets();
				continue;
			}

			// PVS SEE pruning
			int see_thresh = quiet ? see_quiet() * depth : see_noisy() * depth;
			if (depth <= 8 && !pos.see(m, see_thresh - hist * see_hist() / 1024)) {
				continue;
			}
		}

		move_index++;

		ss->cont_hist = &ti.thread_hist.cont_hist[pos.side][pos.mailbox[m.src()] & 7][m.dst()];
		ss->corr_hist = &ti.thread_corrhist.corrhist_cont[pos.side][pos.mailbox[m.src()] & 7][m.dst()];

		Position pos_after = pos;
		pos_after.make_move(m);

		arch::prefetch(&ttable.TT[pos_after.zobrist & (ttable.TT_SIZE - 1)]);

		ti.am.make_move(pos, m, pos_after);
		ti.rp.push_hash(pos_after.zobrist_without_ep());

		uint64_t nodes_before = 0;
		if (root) nodes_before = nodes[ti.id].get();

		Value score = -VALUE_INFINITE;

		int newdepth = depth - 1 + extension;
		// Principal Variation Search
		if (depth >= 2 && move_index >= 3 + 2 * pv) {
			// Case 1: late moves in nodes
			int r = 0;

			if (quiet)
				r = lmr_a() + lmr_factor[move_index][depth] * lmr_b();
			else
				r = lmr_a_capt() + lmr_factor[move_index][depth] * lmr_b_capt();

			r -= lmr_pv() * pv;

			r += lmr_cutnode() * cutnode;

			int search_depth = std::clamp(newdepth - r / 1024, 0, newdepth);

			score = -negamax<false>(pos_after, ti, ss + 1, search_depth, -alpha - 1, -alpha, ply + 1, true);

			if (score > alpha) {
				score = -negamax<false>(pos_after, ti, ss + 1, newdepth, -alpha - 1, -alpha, ply + 1, !cutnode);

				if (quiet && (score <= alpha || score >= beta)) {
					ti.thread_hist.update_conthist(pos, m, ply, ss,
						hist_bonus(newdepth, postlmr_quad(), postlmr_lin(), postlmr_const()) * (score <= alpha ? -1 : 1));
				}
			}
		} else if (!pv || move_index > 1) {
			// Case 2: early moves in nodes (in pv nodes, skips the first move; in nonpv, includes the first move)
			score = -negamax<false>(pos_after, ti, ss + 1, newdepth, -alpha - 1, -alpha, ply + 1, !cutnode);
		}
		if (pv && (move_index == 1 || score > alpha)) {
			// Case 3: first move in pv nodes or score > alpha
			score = -negamax<true>(pos_after, ti, ss + 1, newdepth, -beta, -alpha, ply + 1, false);
		}

		ti.rp.pop_hash();
		ti.am.pop_move();

		ss->corr_hist = nullptr;
		ss->cont_hist = nullptr;

		if (root) nodecnt[m.src()][m.dst()].fetch_add(nodes[ti.id].get() - nodes_before, std::memory_order_relaxed);

		if (stop_search) return 0;

		if (score > best_score) {
			best_score = score;
			if (score > alpha) {
				alpha = score;
				flag = EXACT;
				best_move = m;
			}
			if (root) {
				ti.pvtable[0][0] = m;
				ti.pvlen[0] = 1;
			}
		}

		if (score >= beta) {
			flag = LOWER_BOUND;

			// Update history
			const int bonus = hist_bonus(depth, hist_quad(), hist_lin(), hist_const());
			if (quiet) {
				ti.thread_hist.update_history(pos, m, ply, ss, bonus);

				for (int i = 0; i < quiets.size(); i++) {
					ti.thread_hist.update_history(pos, quiets[i], ply, ss, -bonus);
				}
			} else {
				ti.thread_hist.update_capthist(pos, m, bonus);
			}

			for (int i = 0; i < noisies.size(); i++) {
				ti.thread_hist.update_capthist(pos, noisies[i], -bonus);
			}

			break;
		}

		if (pos.is_capture(m)) {
			noisies.push_back(m);
		} else {
			quiets.push_back(m);
		}
	}

	if (move_index == 0) { // no legal moves
		if (excl) return alpha;
		else if (in_check) return -VALUE_MATE + ply; // checkmate
		else return 0; // stalemate
	}

	// update corrhist
	bool best_capt = pos.is_capture(best_move), best_promo = best_move.type() == PROMOTION;
	if (!in_check && !(best_move != NullMove && (best_capt || best_promo))
		&& !(flag == UPPER_BOUND && best_score >= cur_eval) && !(flag == LOWER_BOUND && best_score <= cur_eval)) {
		int bonus = (best_score - cur_eval) * depth * corrhist_mul() / 128;
		ti.thread_corrhist.update_corrhist(pos, ss, ply, bonus);
	}

	// save to tt
	if (!excl)
		ttable.store(pos.zobrist, score_to_tt(best_score, ply), raw_eval, depth, flag, false, best_move);

	return best_score;
}

void iterativedeepening(Position &pos, ThreadInfo &ti, int depth) {
	Move best_move = NullMove;
	Value score = -VALUE_INFINITE;

	int consec_bm = 1;

	for (int d = 1; d <= depth; d++) {
		if (d >= 4) {
			// Aspiration windows
			int cur_sz = asp_window();
			int alpha = std::max(score - cur_sz, -VALUE_INFINITE);
			int beta = std::min(score + cur_sz, (int)VALUE_INFINITE);
			while (true) {
				score = negamax<true, true>(pos, ti, ti.ss, d, alpha, beta);
				if (stop_search) break;
				
				cur_sz *= 2;

				if (score <= alpha) {
					alpha = std::max(score - cur_sz, -VALUE_INFINITE);
				} else if (score >= beta) {
					beta = std::min(score + cur_sz, (int)VALUE_INFINITE);
				} else {
					break;
				}
			}
		} else score = negamax<true, true>(pos, ti, ti.ss, d);

		if (stop_search) break;

		if (ti.is_main) {
			auto elapsed = std::chrono::steady_clock::now() - start;

			uint64_t tot_nodes = 0;
			for (int i = 0; i < num_threads; i++) {
				tot_nodes += nodes[i].get();
			}
			
			std::cout << "info depth " << d << " score " << score_to_uci(score) << " nodes " << tot_nodes << " nps "
					<< int(tot_nodes / (std::chrono::duration<double>(elapsed).count())) << " time "
					<< std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count() << " pv";
			for (int i = 0; i < ti.pvlen[0]; i++) {
				std::cout << ' ' << ti.pvtable[0][i].to_string();
			}
			std::cout << std::endl;

			if (ti.pvtable[0][0] != best_move) {
				consec_bm = 1;
			} else {
				consec_bm++;
			}

			best_move = ti.pvtable[0][0];

			int soft_limit = remtime * (tm_soft_rem() / 100.0) + inc * (tm_soft_inc() / 100.0);

			double soft_mul = 1.0;
			uint64_t bm_nodes = nodecnt[best_move.src()][best_move.dst()].load(std::memory_order_relaxed);
			soft_mul *= std::clamp((tm_node_base() - tm_node_mul() * bm_nodes / (double)tot_nodes) / 100.0, 0.8, 1.8);

			if (d >= 6) {
				int bm_stab = tm_bm_base() - tm_bm_mul() * consec_bm;
				soft_mul *= std::clamp(bm_stab / 100.0, 0.8, 1.8);
			}

			if (elapsed > std::chrono::milliseconds(soft_limit) * soft_mul) {
				stop_search = true;
				break;
			}
		}
	}

	if (ti.is_main) {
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
