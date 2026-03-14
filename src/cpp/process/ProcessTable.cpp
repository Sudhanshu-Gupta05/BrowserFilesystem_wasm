#include "ProcessTable.hpp"
#include "../filesystem/ErrorCode.hpp"
#include <stdexcept>

namespace wfs {

// ----------------------------------------------------------------
// Internal helpers
// ----------------------------------------------------------------

ProcessRecord& ProcessTable::_get(Pid pid) {
    auto it = _table.find(pid);
    if (it == _table.end())
        throw FileSystemError(ErrorCode::invalid_handle, "unknown pid " + std::to_string(pid));
    return it->second;
}

// ----------------------------------------------------------------
// spawn
// ----------------------------------------------------------------

Pid ProcessTable::spawn(std::string name, Pid ppid) {
    Pid pid = _next_pid.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lk(_mutex);
    ProcessRecord rec;
    rec.pid   = pid;
    rec.ppid  = ppid;
    rec.name  = std::move(name);
    rec.state = ProcessState::created;
    _table.emplace(pid, std::move(rec));
    return pid;
}

// ----------------------------------------------------------------
// mark_running
// ----------------------------------------------------------------

void ProcessTable::mark_running(Pid pid) {
    std::lock_guard<std::mutex> lk(_mutex);
    auto& rec = _get(pid);
    if (rec.state == ProcessState::created)
        rec.state = ProcessState::running;
}

// ----------------------------------------------------------------
// Signal dispatch (internal, called with lock held)
// ----------------------------------------------------------------

void ProcessTable::_dispatch(ProcessRecord& rec, Signal sig) {
    // If process is stopped (SIGSTOP) queue the signal for later
    if (rec.state == ProcessState::stopped && sig != Signal::cont
        && sig != Signal::kill) {
        rec.pending_signals.push_back(sig);
        return;
    }

    // kill: unconditional immediate death
    if (sig == Signal::kill) {
        rec.state     = ProcessState::zombie;
        rec.exit_code = -static_cast<int>(Signal::kill);
        if (rec.on_exit_cb) rec.on_exit_cb(rec.pid, rec.exit_code);
        return;
    }

    // stop: pause
    if (sig == Signal::stop) {
        rec.state = ProcessState::stopped;
        return;
    }

    // cont: resume + drain pending signals
    if (sig == Signal::cont) {
        rec.state = ProcessState::running;
        auto pending = std::move(rec.pending_signals);
        rec.pending_signals.clear();
        for (auto ps : pending) _dispatch(rec, ps);
        return;
    }

    // Look up registered handler
    auto it = rec.signal_handlers.find(static_cast<std::uint8_t>(sig));
    if (it != rec.signal_handlers.end()) {
        switch (it->second.type) {
            case SignalHandlerType::ignore:
                return;
            case SignalHandlerType::custom:
                if (it->second.fn) it->second.fn(sig);
                return;
            case SignalHandlerType::default_action:
                break;
        }
    }

    // Apply default disposition
    switch (default_disposition(sig)) {
        case SignalDisposition::terminate:
        case SignalDisposition::dump:
            rec.state     = ProcessState::stopping;
            // JS side will call on_worker_exit once the Worker acknowledges
            break;
        case SignalDisposition::ignore:
            break;
        case SignalDisposition::stop:
            rec.state = ProcessState::stopped;
            break;
        case SignalDisposition::cont:
            rec.state = ProcessState::running;
            break;
    }
}

// ----------------------------------------------------------------
// send_signal
// ----------------------------------------------------------------

bool ProcessTable::send_signal(Pid pid, Signal sig) {
    std::lock_guard<std::mutex> lk(_mutex);
    auto it = _table.find(pid);
    if (it == _table.end()) return false;
    _dispatch(it->second, sig);
    return true;
}

// ----------------------------------------------------------------
// Signal handler registration
// ----------------------------------------------------------------

bool ProcessTable::set_handler(Pid pid, Signal sig, std::function<void(Signal)> fn) {
    if (signal_is_uncatchable(sig)) return false;
    std::lock_guard<std::mutex> lk(_mutex);
    auto it = _table.find(pid);
    if (it == _table.end()) return false;
    auto& h = it->second.signal_handlers[static_cast<std::uint8_t>(sig)];
    h.type = SignalHandlerType::custom;
    h.fn   = std::move(fn);
    return true;
}

bool ProcessTable::ignore_signal(Pid pid, Signal sig) {
    if (signal_is_uncatchable(sig)) return false;
    std::lock_guard<std::mutex> lk(_mutex);
    auto it = _table.find(pid);
    if (it == _table.end()) return false;
    it->second.signal_handlers[static_cast<std::uint8_t>(sig)].type =
        SignalHandlerType::ignore;
    return true;
}

bool ProcessTable::reset_handler(Pid pid, Signal sig) {
    std::lock_guard<std::mutex> lk(_mutex);
    auto it = _table.find(pid);
    if (it == _table.end()) return false;
    it->second.signal_handlers.erase(static_cast<std::uint8_t>(sig));
    return true;
}

// ----------------------------------------------------------------
// on_worker_exit / wait / reap
// ----------------------------------------------------------------

void ProcessTable::on_worker_exit(Pid pid, int exit_code) {
    std::lock_guard<std::mutex> lk(_mutex);
    auto it = _table.find(pid);
    if (it == _table.end()) return;
    auto& rec     = it->second;
    rec.state     = ProcessState::zombie;
    rec.exit_code = exit_code;
    if (rec.on_exit_cb) rec.on_exit_cb(pid, exit_code);

    // Notify parent via SIGCHLD
    if (rec.ppid != kInvalidPid) {
        auto pit = _table.find(rec.ppid);
        if (pit != _table.end()) _dispatch(pit->second, Signal::chld);
    }
}

std::optional<int> ProcessTable::wait(Pid pid) {
    std::lock_guard<std::mutex> lk(_mutex);
    auto it = _table.find(pid);
    if (it == _table.end()) return std::nullopt;
    if (it->second.state == ProcessState::zombie || it->second.state == ProcessState::dead)
        return it->second.exit_code;
    return std::nullopt;
}

void ProcessTable::reap(Pid pid) {
    std::lock_guard<std::mutex> lk(_mutex);
    auto it = _table.find(pid);
    if (it != _table.end()) {
        it->second.state = ProcessState::dead;
        _table.erase(it);
    }
}

// ----------------------------------------------------------------
// Diagnostics
// ----------------------------------------------------------------

std::vector<ProcessTable::Snapshot> ProcessTable::list() const {
    std::lock_guard<std::mutex> lk(_mutex);
    std::vector<Snapshot> out;
    out.reserve(_table.size());
    for (auto& [pid, rec] : _table) {
        out.push_back({rec.pid, rec.name, rec.state, rec.exit_code});
    }
    return out;
}

ProcessState ProcessTable::state_of(Pid pid) const {
    std::lock_guard<std::mutex> lk(_mutex);
    auto it = _table.find(pid);
    if (it == _table.end()) return ProcessState::dead;
    return it->second.state;
}

} // namespace wfs
