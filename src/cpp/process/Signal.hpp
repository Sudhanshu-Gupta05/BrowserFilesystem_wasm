#pragma once
#include <cstdint>
#include <string_view>

// NOTE: POSIX signal names (SIGHUP, SIGINT, etc.) are #defined as integers
// by <sys/signal.h>.  We use lowercase enum values to avoid macro collisions
// while keeping the integer values identical to the POSIX constants.

namespace wfs {

enum class Signal : std::uint8_t {
    hup       =  1,   // SIGHUP  — terminal hangup / parent exit
    interrupt =  2,   // SIGINT  — Ctrl+C keyboard interrupt
    quit      =  3,   // SIGQUIT — Ctrl+\ quit with core dump
    kill      =  9,   // SIGKILL — forceful kill, cannot be caught or ignored
    term      = 15,   // SIGTERM — graceful termination request
    stop      = 17,   // SIGSTOP — pause process (Ctrl+Z equivalent)
    cont      = 18,   // SIGCONT — resume paused process
    chld      = 20,   // SIGCHLD — child process state changed
    usr1      = 30,   // SIGUSR1 — application-defined
    usr2      = 31,   // SIGUSR2 — application-defined
};

constexpr std::string_view signal_name(Signal s) noexcept {
    switch (s) {
        case Signal::hup:       return "SIGHUP";
        case Signal::interrupt: return "SIGINT";
        case Signal::quit:      return "SIGQUIT";
        case Signal::kill:      return "SIGKILL";
        case Signal::term:      return "SIGTERM";
        case Signal::stop:      return "SIGSTOP";
        case Signal::cont:      return "SIGCONT";
        case Signal::chld:      return "SIGCHLD";
        case Signal::usr1:      return "SIGUSR1";
        case Signal::usr2:      return "SIGUSR2";
    }
    return "SIG?";
}

enum class SignalDisposition : std::uint8_t {
    terminate,
    ignore,
    stop,
    cont,
    dump,
};

constexpr SignalDisposition default_disposition(Signal s) noexcept {
    switch (s) {
        case Signal::hup:       return SignalDisposition::terminate;
        case Signal::interrupt: return SignalDisposition::terminate;
        case Signal::quit:      return SignalDisposition::dump;
        case Signal::kill:      return SignalDisposition::terminate;
        case Signal::term:      return SignalDisposition::terminate;
        case Signal::stop:      return SignalDisposition::stop;
        case Signal::cont:      return SignalDisposition::cont;
        case Signal::chld:      return SignalDisposition::ignore;
        case Signal::usr1:      return SignalDisposition::terminate;
        case Signal::usr2:      return SignalDisposition::terminate;
    }
    return SignalDisposition::terminate;
}

constexpr bool signal_is_uncatchable(Signal s) noexcept {
    return s == Signal::kill || s == Signal::stop;
}

} // namespace wfs
