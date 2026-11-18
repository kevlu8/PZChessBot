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
#include "numa.hpp"
#include "search.hpp"

#include <barrier>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <vector>

class Pool {
private:
	struct FreeNetwork {
		void operator()(Network *net) const {
			net->~Network();
			large_free(net, sizeof(Network));
		}
	};

	size_t num_threads = 0;
	std::vector<numa::Node> placement;
	std::vector<std::unique_ptr<Network, FreeNetwork>> networks;
	std::vector<std::thread> threads;
	Position pos;
	ThreadInfo *tis;

	std::unique_ptr<std::barrier<>> start_barrier, ready_barrier, finish_barrier;
	std::shared_mutex mtx;
	enum Job { SEARCH, CLEAR_HASH, CLEAR_HISTORY, STOP };
	Job job;

	int depth;

	bool start_workers();
	void stop_workers();
	void thread_loop(size_t i);
	void run(Job task);

public:
	explicit Pool(size_t num = 1) {
		resize(num);
	}

	~Pool() {
		stop_workers();
	}

	void resize(size_t num, numa::Policy policy = numa::AUTO);

	const std::vector<numa::Node> &numa_nodes() const {
		return placement;
	}

	void search(Position &pos, RepetitionHandler &rp, int64_t time, int64_t inc, int64_t movetime, int depth, int64_t maxnodes, bool quiet);

	void clear_hash(size_t size);
	void clear_search_vars();

	ThreadInfo &get_ti(size_t i) {
		return tis[i];
	}

	std::pair<Move, Value> wait_finished();
};
