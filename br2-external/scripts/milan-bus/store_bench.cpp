// SPDX-FileCopyrightText: 2027 Kebag Logic
// SPDX-License-Identifier: CERN-OHL-W-2.0
// store_bench.cpp: see store_bench.h.

#include "store_bench.h"

#include <cerrno>
#include <memory>
#include <thread>

namespace bench {

namespace {
const struct nvm_flash* flash;
bool is_open, is_dead;
}  // namespace

std::atomic<bool> worker_held;

std::string start() {
    saved_state_layout layout;
    const char* why = store_layout(&layout);
    if (!why) why = saved_state_open(kName.c_str(), &layout, &flash);
    if (why) return why;
    is_open = true;
    is_dead = false;
    nvm_smodel_reset();
    nvm_store_boot(flash, &nvm_smodel_port);
    return "";
}

void stop() {
    if (is_open) saved_state_close();
    is_open = false;
}

const struct nvm_flash& port() { return *flash; }

void change(unsigned seed) {
    for (nvm_rec r = nvm_rec_first(); r.ok; r = nvm_rec_next(r)) {
        if (r.index != 0) continue;
        std::vector<std::uint8_t> value(r.plen);
        for (unsigned j = 0; j < r.plen; ++j) value[j] = static_cast<std::uint8_t>(r.id * 131u + j * 17u + seed * 29u);
        nvm_smodel_set(r.id, value.data(), r.plen);
        nvm_store_changed(r.group, r.index);
    }
}

State state() {
    State out;
    for (nvm_rec r = nvm_rec_first(); r.ok; r = nvm_rec_next(r)) {
        const std::uint8_t* value = nvm_smodel_value(r.id);
        out[r.id] = {nvm_smodel_valid(r.id), {value, value + r.plen}};
    }
    return out;
}

void let_worker_run() {
    while (flash->busy(flash->ctx) == 1 && !worker_held) std::this_thread::yield();
}

void step() {
    disk::advance_us(10000);
    nvm_store_service();
    let_worker_run();
}

void run(const std::function<bool()>& until) {
    const auto settled = [] {
        const nvm_status* s = nvm_store_status();
        return s->phase == NVM_P_HELD || s->phase == NVM_P_OFF ||
               (s->phase == NVM_P_IDLE && !s->dirty && (!s->pending || s->exhausted));
    };
    for (unsigned steps = 0; steps < 20000; ++steps) {
        step();
        if (is_dead || settled() || (until && until())) return;
    }
}

bool save(unsigned seed) {
    const unsigned before = nvm_store_status()->commits_ok;
    change(seed);
    run();
    return !is_dead && nvm_store_status()->commits_ok == before + 1 && !nvm_store_status()->stale;
}

void die_before(unsigned n) { die_inside(n, 0); }

void die_inside(unsigned n, std::size_t bytes) {
    auto left = std::make_shared<unsigned>(n);
    disk::hook = [left, bytes](const disk::Call& call) {
        if ((call.op == disk::Op::Write || call.op == disk::Op::Sync || call.op == disk::Op::Read) && --*left == 0) {
            is_dead = true;
            if (bytes != 0 && call.op == disk::Op::Write)
                disk::kill_inside(bytes);
            else
                disk::kill();
        }
        return 0;
    };
}

}  // namespace bench
