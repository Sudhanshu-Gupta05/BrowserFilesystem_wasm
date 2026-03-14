#pragma once

#include "Signal.hpp"
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace wfs {

using Pid = std::uint32_t;
static constexpr Pid kInvalidPid = 0;

// ----------------------------------------------------------------
// Process lifecycle states
// ----------------------------------------------------------------
enum class ProcessState : std::uint8_t {
    created,   // Registered, JS Worker not yet started
    running,   // Worker active
    stopping,  // SIGTERM delivered, waiting for Worker to exit
    stopped,   // Paused by SIGSTOP
    zombie,    // Worker exited, exit code not yet collected by parent
    dead,      // Exit code collected — entry may be reaped
};

constexpr std::string_view state_name(ProcessState s) noexcept {
    switch (s) {
        case ProcessState::created:  return "created";
        case ProcessState::running:  return "running";
        case ProcessState::stopping: return "stopping";
        case ProcessState::stopped:  return "stopped";
        case ProcessState::zombie:   return "zombie";
        case ProcessState::dead:     return "dead";
    }
    return "?";
}

// ----------------------------------------------------------------
// Per-process signal handler: function<void(Signal)> or SIG_DFL / SIG_IGN
// ----------------------------------------------------------------
enum class SignalHandlerType { default_action, ignore, custom };

struct SignalHandler {
    SignalHandlerType type = SignalHandlerType::default_action;
    std::function<void(Signal)> fn;  // valid only when type == custom
};

// ----------------------------------------------------------------
// Process descriptor — one row in the process table
// ----------------------------------------------------------------
struct ProcessRecord {
    Pid         pid        = kInvalidPid;
    Pid         ppid       = kInvalidPid;   // parent pid
    std::string name;                        // e.g. "vite", "npm"
    ProcessState state     = ProcessState::created;
    int          exit_code = 0;

    // Signal dispatch table — one entry per signal type
    std::unordered_map<std::uint8_t, SignalHandler> signal_handlers;

    // Pending signals not yet delivered (used when process is stopped)
    std::vector<Signal> pending_signals;

    // Called by JS side when Worker posts an 'exit' message
    std::function<void(Pid, int)> on_exit_cb;
};

// ----------------------------------------------------------------
// ProcessTable — the kernel-side process registry
// ----------------------------------------------------------------
class ProcessTable {
public:
    ProcessTable() = default;
    ~ProcessTable() = default;

    ProcessTable(const ProcessTable&) = delete;
    ProcessTable& operator=(const ProcessTable&) = delete;

    // Register a new process; returns its pid.
    Pid spawn(std::string name, Pid ppid = kInvalidPid);

    // Transition to running once the Worker has started.
    void mark_running(Pid pid);

    // Deliver a signal.  Returns false if pid unknown.
    // SIGKILL always marks process dead immediately (JS side must terminate Worker).
    bool send_signal(Pid pid, Signal sig);

    // Install a custom signal handler. Fails silently for uncatchable signals.
    bool set_handler(Pid pid, Signal sig, std::function<void(Signal)> fn);

    // Ignore a signal.
    bool ignore_signal(Pid pid, Signal sig);

    // Reset signal handler to default.
    bool reset_handler(Pid pid, Signal sig);

    // Called when the Worker exits normally (exit code from JS).
    void on_worker_exit(Pid pid, int exit_code);

    // Collect exit status (like waitpid). Returns std::nullopt if still running.
    std::optional<int> wait(Pid pid);

    // Remove dead/zombie entry.
    void reap(Pid pid);

    // Read-only snapshot for diagnostics.
    struct Snapshot {
        Pid          pid;
        std::string  name;
        ProcessState state;
        int          exit_code;
    };
    std::vector<Snapshot> list() const;

    ProcessState state_of(Pid pid) const;

private:
    mutable std::mutex                       _mutex;
    std::unordered_map<Pid, ProcessRecord>   _table;
    std::atomic<Pid>                         _next_pid{1};

    ProcessRecord& _get(Pid pid);
    void           _dispatch(ProcessRecord& rec, Signal sig);
};

} // namespace wfs
