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

int History::get_history(Position &pos, Move move, int ply, SSEntry *line) {
	int score = 0;
	score += get_mainhist(pos, move);
	return score;
}

int History::get_mainhist(Position &pos, Move move) {
	return history[pos.side][move.src()][move.dst()][pos.control(move.src(), !pos.side)][pos.control(move.dst(), !pos.side)];
}

int History::get_conthist(Position &pos, Move move, int ply, SSEntry *line) {
	int score = 0;
	return score;
}

int History::get_capthist(Position &pos, Move move) {
	int score = 0;
	return score;
}

void History::update_history(Position &pos, Move move, int ply, SSEntry *line, Value bonus) {
	update_mainhist(pos, move, bonus);
	update_pawnhist(pos, move, bonus);
	update_conthist(pos, move, ply, line, bonus);
}

void History::update_mainhist(Position &pos, Move move, Value bonus) {
	int cbonus = std::clamp(bonus, (Value)(-MAX_HISTORY), MAX_HISTORY);

	auto update_entry = [=](Value &entry) {
		entry += cbonus - entry * abs(cbonus) / MAX_HISTORY;
	};

	update_entry(history[pos.side][move.src()][move.dst()][pos.control(move.src(), !pos.side)][pos.control(move.dst(), !pos.side)]);
}

void History::update_pawnhist(Position &pos, Move move, Value bonus) {
	int cbonus = std::clamp(bonus, (Value)(-MAX_HISTORY), MAX_HISTORY);

	auto update_entry = [=](Value &entry) {
		entry += cbonus - entry * abs(cbonus) / MAX_HISTORY;
	};

}

void History::update_conthist(Position &pos, Move move, int ply, SSEntry *line, Value bonus) {
	int cbonus = std::clamp(bonus, (Value)(-MAX_HISTORY), MAX_HISTORY);
}

void History::update_capthist(Position &pos, Move move, Value bonus) {
	int cbonus = std::clamp(bonus, (Value)(-MAX_HISTORY), MAX_HISTORY);

}

// Moving exponential average for corrhist
void Corrhist::update_corrhist(Position &pos, SSEntry *line, int ply, int bonus) {
	auto update_entry = [=](Value &entry) {
		int update = std::clamp(bonus, -MAX_CORRHIST / 4, MAX_CORRHIST / 4);
		entry += update - entry * abs(update) / MAX_CORRHIST;
	};

}

void Corrhist::apply_correction(Position &pos, SSEntry *line, int ply, Value &eval) {
	if (abs(eval) >= VALUE_WIN)
		return; // Don't apply correction if we are already at a mate score
	
	int corr = 0;

	eval += corr / 2048;
}
