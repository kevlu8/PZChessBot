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

#include "history.hpp"
#include "params.hpp"

void update_entry(Value &entry, Value bonus) {
	int cbonus = std::clamp(bonus, (Value)(-MAX_HISTORY), MAX_HISTORY);
	entry += cbonus - entry * abs(cbonus) / MAX_HISTORY;
}

int History::get_history(Position &pos, Move move, int ply, SSEntry *line) {
	int score = 0;
	score += get_mainhist(pos, move);
	score += get_conthist(pos, move, ply, line);
	return score;
}

int History::get_mainhist(Position &pos, Move move) {
	return history[pos.side][move.src()][move.dst()][pos.control(move.src(), !pos.side)][pos.control(move.dst(), !pos.side)];
}

int History::get_conthist(Position &pos, Move move, int ply, SSEntry *line) {
	int score = 0;
	if ((line - 1)->cont_hist)
		score += ch1() * (line - 1)->cont_hist->hist[pos.side][pos.mailbox[move.src()] & 7][move.dst()] / 128;
	if ((line - 2)->cont_hist)
		score += ch2() * (line - 2)->cont_hist->hist[pos.side][pos.mailbox[move.src()] & 7][move.dst()] / 128;
	if ((line - 4)->cont_hist)
		score += ch4() * (line - 4)->cont_hist->hist[pos.side][pos.mailbox[move.src()] & 7][move.dst()] / 128;
	return score;
}

int History::get_capthist(Position &pos, Move move) {
	int dst_piece = 0;

	if (move.type() == EN_PASSANT) {
		dst_piece = PAWN;
	} else if (move.type() == PROMOTION) {
		dst_piece = move.promotion() + KNIGHT;
	} else {
		dst_piece = pos.mailbox[move.dst()] & 7;
	}

	if (dst_piece >= 6) {
		throw std::runtime_error("t'es un gros fils de pute");
	}

	return capthist[pos.side][pos.mailbox[move.src()] & 7][dst_piece][move.dst()];
}

void History::update_history(Position &pos, Move move, int ply, SSEntry *line, Value bonus) {
	update_mainhist(pos, move, bonus);
	update_pawnhist(pos, move, bonus);
	update_conthist(pos, move, ply, line, bonus);
}

void History::update_mainhist(Position &pos, Move move, Value bonus) {
	update_entry(history[pos.side][move.src()][move.dst()][pos.control(move.src(), !pos.side)][pos.control(move.dst(), !pos.side)], bonus);
}

void History::update_pawnhist(Position &pos, Move move, Value bonus) {

}

void History::update_conthist(Position &pos, Move move, int ply, SSEntry *line, Value bonus) {
	if ((line - 1)->cont_hist)
		update_entry((line - 1)->cont_hist->hist[pos.side][pos.mailbox[move.src()] & 7][move.dst()], bonus);
	if ((line - 2)->cont_hist)
		update_entry((line - 2)->cont_hist->hist[pos.side][pos.mailbox[move.src()] & 7][move.dst()], bonus);
	if ((line - 4)->cont_hist)
		update_entry((line - 4)->cont_hist->hist[pos.side][pos.mailbox[move.src()] & 7][move.dst()], bonus);
}

void History::update_capthist(Position &pos, Move move, Value bonus) {
	int dst_piece = 0;

	if (move.type() == EN_PASSANT) {
		dst_piece = PAWN;
	} else if (move.type() == PROMOTION) {
		dst_piece = move.promotion() + KNIGHT;
	} else {
		dst_piece = pos.mailbox[move.dst()] & 7;
	}

	if (dst_piece >= 6) {
		throw std::runtime_error("t'es un grand fils de pute");
	}

	update_entry(capthist[pos.side][pos.mailbox[move.src()] & 7][dst_piece][move.dst()], bonus);
}

// Moving exponential average for corrhist
void Corrhist::update_corrhist(Position &pos, SSEntry *line, int ply, int bonus) {
	auto update_entry = [=](Value &entry) {
		int update = std::clamp(bonus, -MAX_CORRHIST / 4, MAX_CORRHIST / 4);
		entry += update - entry * abs(update) / MAX_CORRHIST;
	};

	update_entry(corrhist_ps[pos.side][pos.pawn_hash() % CORRHIST_SZ]);
	update_entry(corrhist_np[pos.side][WHITE][pos.nonpawn_hash(WHITE) % CORRHIST_SZ]);
	update_entry(corrhist_np[pos.side][BLACK][pos.nonpawn_hash(BLACK) % CORRHIST_SZ]);

	if ((line - 2)->corr_hist)
		update_entry((line - 2)->corr_hist->hist[pos.side][pos.mailbox[(line - 1)->move.src()] & 7][(line - 1)->move.dst()]);
}

void Corrhist::apply_correction(Position &pos, SSEntry *line, int ply, Value &eval) {
	if (abs(eval) >= VALUE_WIN)
		return; // Don't apply correction if we are already at a mate score
	
	int corr = 0;

	corr += corr_pawn() * corrhist_ps[pos.side][pos.pawn_hash() % CORRHIST_SZ];
	corr += corr_np() * corrhist_np[pos.side][WHITE][pos.nonpawn_hash(WHITE) % CORRHIST_SZ];
	corr += corr_np() * corrhist_np[pos.side][BLACK][pos.nonpawn_hash(BLACK) % CORRHIST_SZ];

	if ((line - 2)->corr_hist)
		corr += corr_cont1() * (line - 2)->corr_hist->hist[pos.side][pos.mailbox[(line - 1)->move.src()] & 7][(line - 1)->move.dst()];

	eval += corr / 2048;
}
