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
TUNE(qs_see, 0, -20, 20, 4);
TUNE(rfp_margin, 80, 20, 120, 15);
TUNE(se_margin, 128, 32, 256, 16); // quantized to 32
TUNE(fut_base, 360, 0, 800, 40);
TUNE(fut_mul, 80, 0, 200, 20);
TUNE(see_quiet, -60, -100, 0, 10);
TUNE(see_noisy, -40, -80, 0, 8);
TUNE(lmr_a, 788, 0, 1536, 64);
TUNE(lmr_b, 434, 0, 1024, 48);
TUNE(hist_quad, 64, 0, 160, 20); // quantized to 32
TUNE(hist_lin, 5, 0, 10, 1);
TUNE(hist_const, 100, 0, 200, 20);
TUNE(asp_window, 30, 0, 50, 5);

TUNE(tm_hard_rem, 20, 0, 100, 4);
TUNE(tm_hard_inc, 60, 0, 100, 4);
TUNE(tm_soft_rem, 5, 0, 100, 2);
TUNE(tm_soft_inc, 60, 0, 100, 4);
TUNE(tm_node_base, 130, 80, 200, 8);
TUNE(tm_node_mul, 100, 50, 200, 6);

TUNE(corr_ps, 166, 64, 256, 12);
TUNE(corr_np, 173, 64, 256, 12);
TUNE(corr_maj, 73, 32, 128, 8);
TUNE(corr_min, 71, 32, 128, 8);
TUNE(corr_cont, 186, 64, 256, 16);
TUNE(corr_cont2, 169, 64, 256, 16);
TUNE(corr_threat, 86, 64, 256, 8);
TUNE(badnoisy_threshold, -100, -200, 200, 10);
