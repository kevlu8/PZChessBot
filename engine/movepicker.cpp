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

#include "movepicker.hpp"
#include "params.hpp"

std::pair<Move, int> pick_next(pzstd::vector<std::pair<Move, int>> &scores, int &end) {
	if (end == 0) return {NullMove, 0}; // Ran out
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
	std::swap(scores[idx], scores[--end]);
	return {best_move, best_score};
}

MovePicker::MovePicker(Position &pos, Move tt_move, History *hist, int ply, SSEntry *line) : pos(pos), history(hist), ply(ply), line(line) {
	if (tt_move != NullMove) {
		this->tt_move = tt_move;
	}
	stage = MP_STAGE_TT;
}

MovePicker::MovePicker(Position &pos, bool skip_quiets, Move tt_move, History *hist, int ply, SSEntry *line) : pos(pos), history(hist), ply(ply), line(line), qskip(skip_quiets) {
	if (tt_move != NullMove) {
		if (skip_quiets && !pos.is_capture(tt_move)) {
			this->tt_move = NullMove;
		} else {
			this->tt_move = tt_move;
		}
	}
	stage = MP_QS_TT;
}

Move MovePicker::next() {
	if (stage == MP_STAGE_DONE)
		return NullMove;

	if (stage == MP_STAGE_TT) {
		stage = MP_STAGE_GEN;
		if (tt_move != NullMove && pos.is_pseudolegal(tt_move)) {
			return tt_move;
		}
	}

	if (stage == MP_STAGE_GEN) {
		stage = MP_STAGE_GOODNOISY;
		pos.legal_moves(moves);

		for (Move move : moves) {
			if (move == tt_move) continue; // already searched this move

			int score = 0;

			bool capt = pos.is_capture(move);
			bool promo = move.type() == PROMOTION;

			if (capt) {
				score += MVV[pos.mailbox[move.dst()] & 7] + history->get_capthist(pos, move);
				if (promo) score += MVV[move.promotion() + KNIGHT];

				if (pos.see(move, -score / badnoisy_div())) {
					noisy_scores.push_back({move, score});
				} else {
					bad_noisy.push_back(move);
				}
			} else if (promo) {
				score += MVV[move.promotion() + KNIGHT] + history->get_capthist(pos, move);
				noisy_scores.push_back({move, score});
			} else {
				score = history->get_history(pos, move, ply, line);
				quiet_scores.push_back({move, score});
			}
		}

		end = noisy_scores.size();
	}

	if (stage == MP_STAGE_GOODNOISY) {
		if (end == 0) {
			stage = MP_STAGE_QUIET;
			end = quiet_scores.size();
			return next();
		}
		auto [move, score] = pick_next(noisy_scores, end);
		if (move != NullMove) return move;
		stage = MP_STAGE_QUIET;
		end = quiet_scores.size();
	}

	if (stage == MP_STAGE_QUIET) {
		if (end == 0 || qskip) {
			stage = MP_STAGE_BADNOISY;
			end = 0;
			return next();
		}
		auto [move, score] = pick_next(quiet_scores, end);
		if (move != NullMove) return move;
		stage = MP_STAGE_BADNOISY;
		end = 0;
	}

	if (stage == MP_STAGE_BADNOISY) {
		if (end == bad_noisy.size()) {
			stage = MP_STAGE_DONE;
			return NullMove;
		}
		auto move = bad_noisy[end++];
		return move;
	}

	if (stage == MP_QS_TT) {
		stage = MP_QS_GEN;
		if (tt_move != NullMove && pos.is_pseudolegal(tt_move)) {
			return tt_move;
		}
	}

	if (stage == MP_QS_GEN) {
		stage = MP_QS_MOVES;
		if (qskip) {
			pos.captures(moves);
		} else {
			pos.legal_moves(moves);
		}

		for (Move move : moves) {
			int score = 0;

			bool capt = pos.is_capture(move);
			bool promo = move.type() == PROMOTION;

			if (capt) {
				score += 100000 + MVV[pos.mailbox[move.dst()] & 7] + history->get_capthist(pos, move);
			} else if (promo) {
				score += 100000 + MVV[move.promotion() + KNIGHT] + history->get_capthist(pos, move);
			} else {
				score += history->get_history(pos, move, ply, line);
			}

			noisy_scores.push_back({move, score});
		}

		end = noisy_scores.size();
	}

	if (stage == MP_QS_MOVES) {
		if (end == 0) {
			stage = MP_STAGE_DONE;
			return NullMove;
		}
		auto [move, score] = pick_next(noisy_scores, end);
		if (qskip) {
			while (move != NullMove && !pos.is_capture(move)) {
				auto [m, s] = pick_next(noisy_scores, end);
				move = m;
			}
		}
		if (move != NullMove) return move;
		stage = MP_STAGE_DONE;
	}

	if (stage == MP_STAGE_DONE) {
		return NullMove;
	}

	std::cout << "Invalid MovePicker stage: " << stage << std::endl;
	throw std::runtime_error("Il faut que vous mouriez");
}
