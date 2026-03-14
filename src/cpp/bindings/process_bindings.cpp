#ifdef __EMSCRIPTEN__
#include <emscripten/bind.h>
#include <emscripten/val.h>

#include "../process/ProcessTable.hpp"
#include "../process/Signal.hpp"

using namespace emscripten;
using namespace wfs;

// JS-friendly wrapper — owns a ProcessTable, adapts C++ API to embind types.
class ProcessTableJS {
public:
    ProcessTableJS() = default;

    // Spawn: returns pid
    unsigned spawn(const std::string& name, unsigned ppid) {
        return _table.spawn(name, static_cast<Pid>(ppid));
    }

    void mark_running(unsigned pid) {
        _table.mark_running(static_cast<Pid>(pid));
    }

    // deliver_signal(pid, signum) — signum matches Signal enum values
    bool deliver_signal(unsigned pid, unsigned signum) {
        return _table.send_signal(static_cast<Pid>(pid),
                                   static_cast<Signal>(signum));
    }

    // Register a JS callback as the signal handler
    bool set_handler(unsigned pid, unsigned signum, val callback) {
        if (val::global("WasmFilesystem").isNull()) return false;
        return _table.set_handler(
            static_cast<Pid>(pid),
            static_cast<Signal>(signum),
            [callback](Signal s) mutable {
                callback(static_cast<unsigned>(s));
            });
    }

    bool ignore_signal(unsigned pid, unsigned signum) {
        return _table.ignore_signal(static_cast<Pid>(pid),
                                     static_cast<Signal>(signum));
    }

    bool reset_handler(unsigned pid, unsigned signum) {
        return _table.reset_handler(static_cast<Pid>(pid),
                                     static_cast<Signal>(signum));
    }

    // Called by JS Worker 'exit' listener
    void on_worker_exit(unsigned pid, int exit_code) {
        _table.on_worker_exit(static_cast<Pid>(pid), exit_code);
    }

    // Returns exit code or -1 if still running
    int wait(unsigned pid) {
        auto result = _table.wait(static_cast<Pid>(pid));
        return result.has_value() ? *result : -1;
    }

    bool has_exited(unsigned pid) {
        return _table.wait(static_cast<Pid>(pid)).has_value();
    }

    void reap(unsigned pid) {
        _table.reap(static_cast<Pid>(pid));
    }

    // Returns JS array of {pid, name, state, exitCode}
    val list() const {
        val arr = val::array();
        int i = 0;
        for (auto& snap : _table.list()) {
            val obj = val::object();
            obj.set("pid",      snap.pid);
            obj.set("name",     snap.name);
            obj.set("state",    std::string(state_name(snap.state)));
            obj.set("exitCode", snap.exit_code);
            arr.set(i++, obj);
        }
        return arr;
    }

    std::string state_of(unsigned pid) const {
        return std::string(state_name(_table.state_of(static_cast<Pid>(pid))));
    }

private:
    ProcessTable _table;
};

EMSCRIPTEN_BINDINGS(wasm_process) {

    // Signal number constants
    constant("SIG_HUP",  static_cast<unsigned>(Signal::hup));
    constant("SIG_INT",  static_cast<unsigned>(Signal::interrupt));
    constant("SIG_QUIT", static_cast<unsigned>(Signal::quit));
    constant("SIG_KILL", static_cast<unsigned>(Signal::kill));
    constant("SIG_TERM", static_cast<unsigned>(Signal::term));
    constant("SIG_STOP", static_cast<unsigned>(Signal::stop));
    constant("SIG_CONT", static_cast<unsigned>(Signal::cont));
    constant("SIG_CHLD", static_cast<unsigned>(Signal::chld));
    constant("SIG_USR1", static_cast<unsigned>(Signal::usr1));
    constant("SIG_USR2", static_cast<unsigned>(Signal::usr2));

    class_<ProcessTableJS>("ProcessTable")
        .constructor<>()
        .function("spawn",          &ProcessTableJS::spawn)
        .function("markRunning",    &ProcessTableJS::mark_running)
        .function("deliverSignal",  &ProcessTableJS::deliver_signal)
        .function("setHandler",     &ProcessTableJS::set_handler)
        .function("ignoreSignal",   &ProcessTableJS::ignore_signal)
        .function("resetHandler",   &ProcessTableJS::reset_handler)
        .function("onWorkerExit",   &ProcessTableJS::on_worker_exit)
        .function("wait",           &ProcessTableJS::wait)
        .function("hasExited",      &ProcessTableJS::has_exited)
        .function("reap",           &ProcessTableJS::reap)
        .function("list",           &ProcessTableJS::list)
        .function("stateOf",        &ProcessTableJS::state_of);
}

#endif // __EMSCRIPTEN__
