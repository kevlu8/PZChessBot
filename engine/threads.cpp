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

#include "threads.hpp"

#ifdef __linux__
#include <pthread.h>
#endif

void raise_thread_stack_size() {
#ifdef __linux__
	constexpr size_t STACK_SIZE = 8 * 1024 * 1024; // 8 MB
	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, STACK_SIZE);
	pthread_setattr_default_np(&attr);
	pthread_attr_destroy(&attr);
#endif
}

void Pool::stop_workers() {
	if (threads.empty())
		return;

	job = STOP;
	start_barrier->arrive_and_wait();
	for (auto &t : threads)
		t.join();
	threads.clear();
	for (int i = 0; i < num_threads; i++)
		tis[i].~ThreadInfo();
	large_free(tis, num_threads * sizeof(ThreadInfo));
}

void Pool::resize(size_t num, numa::Policy policy) {
	auto next = numa::plan(num, policy);
	if (placement == next)
		return;

	std::unique_lock lock(mtx);
	bool was_bound = !placement.empty() && !placement.front().cpus.empty();
	stop_workers();
	if (was_bound || !next.front().cpus.empty())
		networks.clear();
	num_threads = num;
	placement = std::move(next);
	tis = (ThreadInfo *)large_alloc(num_threads * sizeof(ThreadInfo));
	start_barrier = std::make_unique<std::barrier<>>(num_threads + 1);
	ready_barrier = std::make_unique<std::barrier<>>(num_threads + 1);
	finish_barrier = std::make_unique<std::barrier<>>(num_threads);

	if (!start_workers()) {
		std::cout << "info string le NUMA est décrissé" << std::endl;
		placement = numa::plan(num, numa::NONE);
		start_workers();
	}

	if (!ttable.TT || was_bound || !placement.front().cpus.empty()) {
		ttable.allocate(ttable.TT_SIZE);
		run(CLEAR_HASH);
	}
}

bool Pool::start_workers() {
	bool load = networks.empty();
	for (int n = networks.size(); n < placement.size(); n++)
		networks.emplace_back(new (large_alloc(sizeof(Network))) Network);

	std::atomic<bool> failed = false;
	std::barrier<> sync(num_threads);
	for (int n = 0; n < placement.size(); n++) {
		for (int j = 0; j < placement[n].threads; j++) {
			size_t i = threads.size();
			threads.emplace_back([this, &failed, &sync, load, i, n, j] {
				if (!numa::bind(placement[n]))
					failed = true;
				sync.arrive_and_wait();
				if (failed) {
					ready_barrier->arrive_and_wait();
					return;
				}

				// Load the net once per node after binding
				if (load && j == 0)
					networks[n]->load();
				sync.arrive_and_wait();

				new (&tis[i]) ThreadInfo(*networks[n]);
				ready_barrier->arrive_and_wait();
				thread_loop(i);
			});
		}
	}
	ready_barrier->arrive_and_wait();
	if (!failed)
		return true;

	// Retry without binding any threads
	for (auto &t : threads)
		t.join();
	threads.clear();
	networks.clear();
	return false;
}

void Pool::run(Job task) {
	job = task;
	start_barrier->arrive_and_wait();
	ready_barrier->arrive_and_wait();
}

void Pool::clear_hash(size_t size) {
	std::unique_lock lock(mtx);
	if (size != ttable.TT_SIZE)
		ttable.allocate(size);
	run(CLEAR_HASH);
}

void Pool::clear_search_vars() {
	std::unique_lock lock(mtx);
	run(CLEAR_HISTORY);
}

void Pool::thread_loop(size_t i) {
	while (true) {
		start_barrier->arrive_and_wait();
		switch (job) {
		case STOP:
			return;
		case CLEAR_HASH:
			if (i == 0)
				ttable.age = 0;
			ttable.clear_range(i, num_threads);
			ready_barrier->arrive_and_wait();
			break;
		case CLEAR_HISTORY:
			::clear_search_vars(tis[i]);
			ready_barrier->arrive_and_wait();
			break;
		case SEARCH: {
			std::shared_lock lock(mtx);
			if (i == 0)
				ttable.inc_gen();
			tis[i].am.full_refresh(pos, 0);
			ready_barrier->arrive_and_wait();
			iterativedeepening(pos, tis[i], depth, tis, *finish_barrier);
			break;
		}
		}
	}
}

void Pool::search(Position &pos, RepetitionHandler &rp, int64_t time, int64_t inc, int64_t movetime, int depth, int64_t maxnodes, bool quiet) {
	prepare_search(time, inc, movetime, maxnodes, quiet, num_threads);
	this->depth = depth;
	this->pos = pos;

	for (int t = 0; t < num_threads; t++) {
		ThreadInfo &ti = tis[t];
		ti.rp = rp;
		ti.seldepth = 0;
		ti.maxdepth = 0;
		ti.eval = 0;
		ti.last_finished_pv[0] = NullMove;
		nodes[t] = 0;
		ti.id = t;
		ti.is_main = (t == 0);
	}

	bool rep = false;
	for (int i = rp.hash_hist.size() - 2; i >= 0; i--) {
		if (rp.hash_hist[i] == pos.zobrist_without_ep()) {
			rep = true;
			break;
		}
	}
	tb_moves = tbman.probe_moves(pos, rep);

	run(SEARCH);
}

std::pair<Move, Value> Pool::wait_finished() {
	std::unique_lock lock(mtx);

	ThreadInfo &best_thread = tis[0];
	return {best_thread.pvtable[0][0], best_thread.eval};
}
