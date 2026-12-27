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

#include <iostream>
#include <string>
#include <list>

// #define TUNING

struct TunableParam {
    std::string name;
    int value, default_value, min, max, step;

    void print_id() {
        #ifdef TUNING
        std::cout << name << ",int," << default_value << "," << min << "," << max << "," << step << ",0.002" << std::endl;
        #endif
    }

    void print_uci() {
        #ifdef TUNING
        std::cout << "option name " << name << " type spin default " << default_value
                  << " min " << min << " max " << max << std::endl;
        #endif
    }
};

TunableParam &add_tunable(std::string name, int default_value, int min, int max, int step);

void print_uci();
void print_config();
void handle_set(std::string optionname, std::string optionvalue);

#ifdef TUNING

#define TUNE(name, val, min, max, step) \
    inline TunableParam &name##Param = add_tunable(#name, val, min, max, step); \
    inline int name() { return name##Param.value; }

#else

#define TUNE(name, val, min, max, step) \
    inline int name() { return val; }

#endif

// Tunables go below
TUNE(qs_see, -3, -20, 20, 4);
TUNE(rfp_margin, 76, 20, 120, 15);
TUNE(rfp_improving, 19, 0, 40, 5);
TUNE(razor_margin, 229, 0, 400, 20);
TUNE(se_margin, 124, 32, 256, 16); // quantized to 32
TUNE(hp_margin, 2140, 0, 4000, 200);
TUNE(fut_base, 367, 0, 800, 40);
TUNE(fut_mul, 82, 0, 200, 20);
TUNE(dext_base, 28, 0, 64, 4);
TUNE(dext_capt, 1, 0, 64, 4);
TUNE(dext_pv, 135, 0, 256, 12);
TUNE(see_quiet, -63, -100, 0, 10);
TUNE(see_noisy, -38, -80, 0, 8);
TUNE(see_hist, 21, 0, 100, 8);
TUNE(lmr_a, 794, 0, 1536, 64);
TUNE(lmr_b, 495, 0, 1024, 48);
TUNE(lmr_a_capt, 756, 0, 1536, 64);
TUNE(lmr_b_capt, 397, 0, 1024, 48);
TUNE(lmr_pv, 1024, 0, 2048, 128);
TUNE(lmr_cutnode, 1134, 0, 2048, 128);
TUNE(hist_quad, 129, 0, 256, 20); // quantized to 32
TUNE(hist_lin, 121, 0, 256, 20);
TUNE(hist_const, -1, -200, 200, 20);
TUNE(postlmr_quad, 130, 0, 256, 20); // quantized to 32
TUNE(postlmr_lin, 134, 0, 256, 20);
TUNE(postlmr_const, -13, -200, 200, 20);
TUNE(corrhist_mul, 15, 0, 128, 4); // quantized to 128
TUNE(asp_window, 28, 0, 50, 5);

TUNE(tm_hard_rem, 20, 0, 100, 4);
TUNE(tm_hard_inc, 60, 0, 100, 4);
TUNE(tm_soft_rem, 5, 0, 100, 2);
TUNE(tm_soft_inc, 60, 0, 100, 4);
TUNE(tm_node_base, 130, 80, 200, 8);
TUNE(tm_node_mul, 100, 50, 200, 6);
TUNE(tm_bm_base, 160, 100, 300, 8);
TUNE(tm_bm_mul, 20, 0, 100, 5);

TUNE(ch1, 138, 0, 256, 16); // quantized to 128
TUNE(ch2, 129, 0, 256, 16); // quantized to 128
TUNE(ch4, 110, 0, 256, 16); // quantized to 128

TUNE(corr_pawn, 141, 0, 256, 16);
TUNE(corr_np, 138, 0, 256, 16);
TUNE(corr_cont1, 128, 0, 256, 16);

TUNE(badnoisy_div, 46, 1, 100, 8);
