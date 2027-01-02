// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
//
// store_bench.h: the saved-state store as it ships, on our port, on the disk's
// model. The values it saves are the store's own state model (nvm_smodel.h).
//
// CONTAINER_BYTES and the JOURNAL_ numbers come from test_saved_state.py, which
// takes them from milan-fpga's Python, not from the headers under test.

#ifndef STORE_BENCH_H
#define STORE_BENCH_H

#define _Static_assert static_assert
extern "C" {
#include "nvm_klj2.h"
#include "nvm_smodel.h"
#include "nvm_store.h"
#include "saved_state.h"
#include "state_file.h"
#include "state_writer.h"
#include "store_layout.h"
}
#undef _Static_assert

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "state_disk.h"

namespace bench {

inline const std::string kName = "/disk/state";
constexpr std::uint32_t kHead = 4096, kBlock = 65536, kPage = 256;
constexpr std::uint32_t kPages = (CONTAINER_BYTES + kPage - 1) / kPage;
constexpr std::uint32_t kCallsOfASave = 1 + kPages + 1;  // the erase, the pages, the sync

// By record: whether it has a saved value, and the value.
using State = std::map<unsigned, std::pair<int, std::vector<std::uint8_t>>>;

// Opens the port and boots the store on it. "", or the refusal.
std::string start();
// The program's end: the port is closed. After disk::kill, its death.
void stop();
const struct nvm_flash& port();

// A change of one record of each group; another `seed`, other values.
void change(unsigned seed);
State state();

// A hook that holds the worker up sets this meanwhile.
extern std::atomic<bool> worker_held;
// The worker has done what it can: its job has ended, or a hook holds it.
void let_worker_run();
// One step of the store, 10 ms after the last.
void step();
// Steps until nothing is left to save, the store has given up, or `until`.
void run(const std::function<bool()>& until = nullptr);
// change(seed) and run: true when the store then says that it is saved.
bool save(unsigned seed);

// The program dies before its n-th write or sync from now on, counted from 1.
void die_before(unsigned n);

}  // namespace bench

#endif
