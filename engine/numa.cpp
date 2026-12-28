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

#include "numa.hpp"

#include <algorithm>

#ifdef __linux__
#include <cerrno>
#include <cstdio>
#include <dirent.h>
#include <map>
#include <sched.h>
#include <string>
#endif

namespace numa {
#ifdef __linux__
	static int node_of_cpu(int cpu) {
		std::string path = "/sys/devices/system/cpu/cpu" + std::to_string(cpu);
		DIR *dir = opendir(path.c_str());
		if (!dir)
			return -1;

		int node = -1;
		while (dirent *entry = readdir(dir)) {
			if (std::sscanf(entry->d_name, "node%d", &node) == 1)
				break;
		}
		closedir(dir);
		return node;
	}

	static std::vector<Node> discover_numa_nodes(int threads, Policy policy) {
		std::vector<cpu_set_t> allowed(1);
		while (sched_getaffinity(0, allowed.size() * sizeof(cpu_set_t), allowed.data()) != 0) {
			if (errno != EINVAL)
				return {};
			allowed.resize(2 * allowed.size());
		}

		// low threads -> just let the os handle
		int bytes = allowed.size() * sizeof(cpu_set_t);
		int capacity = CPU_COUNT_S(bytes, allowed.data());
		if (policy == AUTO && 2 * threads < capacity)
			return {};

		std::map<int, std::vector<int>> groups;
		for (int cpu = 0; cpu < allowed.size() * CPU_SETSIZE; cpu++) {
			if (!CPU_ISSET_S(cpu, bytes, allowed.data()))
				continue;
			int id = node_of_cpu(cpu);
			if (id < 0)
				return {};
			groups[id].push_back(cpu);
		}

		std::vector<Node> nodes;
		for (auto &[id, cpus] : groups)
			nodes.push_back({id, std::move(cpus)});
		return nodes;
	}

	std::vector<Node> plan(int threads, Policy policy) {
		std::vector<Node> unbound = {{-1, {}, threads}};
		if (policy == NONE || threads == 1)
			return unbound;

		auto nodes = discover_numa_nodes(threads, policy);
		if (nodes.size() < 2)
			return unbound;

		// Pick the node with the lowest (threads + 1) / CPUs
		for (int i = 0; i < threads; i++) {
			auto best = std::min_element(nodes.begin(), nodes.end(), [](const Node &a, const Node &b) {
				return (a.threads + 1) * b.cpus.size() < (b.threads + 1) * a.cpus.size();
			});
			best->threads++;
		}
		std::erase_if(nodes, [](const Node &node) { return node.threads == 0; });
		return nodes;
	}

	bool bind(const Node &node) {
		if (!node.cpus.empty()) {
			std::vector<cpu_set_t> mask(1 + node.cpus.back() / CPU_SETSIZE);
			int bytes = mask.size() * sizeof(cpu_set_t);
			CPU_ZERO_S(bytes, mask.data());
			for (int cpu : node.cpus)
				CPU_SET_S(cpu, bytes, mask.data());
			return sched_setaffinity(0, bytes, mask.data()) == 0;
		}
		return true;
	}
#else
	std::vector<Node> plan(int threads, Policy policy) {
		return {{-1, {}, threads}};
	}

	bool bind(const Node &node) {
		return true;
	}
#endif
}
