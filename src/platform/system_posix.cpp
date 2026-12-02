// Process and lock helpers shared by macOS and Linux.

#include "platform/system.hpp"

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <spawn.h>
#include <string>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

extern char** environ;

namespace screen_ink::sys {

long spawn_self_detached(const std::vector<std::string>& args) {
    const std::string exe = executable_path();
    if (exe.empty()) {
        return 0;
    }
    std::vector<std::string> owned;
    owned.reserve(args.size() + 1);
    owned.push_back(exe);
    owned.insert(owned.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (auto& a : owned) argv.push_back(a.data());
    argv.push_back(nullptr);

    // stdin from /dev/null; output appended to a log next to the daemon's state.
    std::string log_path = state_dir();
    log_path = log_path.empty() ? "/dev/null" : log_path + "/screen-ink.log";

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, log_path.c_str(),
                                     O_WRONLY | O_CREAT | O_APPEND, 0644);
    posix_spawn_file_actions_adddup2(&actions, STDOUT_FILENO, STDERR_FILENO);

    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    // Own session: closing the terminal or stopping the caller doesn't take it down.
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID);

    pid_t pid = 0;
    const int rc = posix_spawn(&pid, exe.c_str(), &actions, &attr, argv.data(), environ);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&actions);
    return rc == 0 ? static_cast<long>(pid) : 0;
}

bool process_alive(long pid) {
    if (pid <= 0) {
        return false;
    }
    return ::kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM;
}

bool terminate_process(long pid) {
    return pid > 0 && ::kill(static_cast<pid_t>(pid), SIGTERM) == 0;
}

bool acquire_instance_lock(const std::string& path) {
    // Close-on-exec, so processes the daemon starts don't inherit (and hold) the lock.
    const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) {
        return false;
    }
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        ::close(fd);
        return false;
    }
    const std::string pid = std::to_string(static_cast<long>(::getpid())) + "\n";
    if (::ftruncate(fd, 0) != 0 || ::write(fd, pid.data(), pid.size()) < 0) {
        // The lock still works without the pid; only --uninstall needs it.
    }
    // Deliberately left open: the lock lasts as long as the process.
    return true;
}

long locked_instance_pid(const std::string& path) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return 0;
    }
    long pid = 0;
    if (::flock(fd, LOCK_SH | LOCK_NB) == 0) {
        ::flock(fd, LOCK_UN); // nobody holds it: no daemon running
    } else {
        char buf[32]{};
        const ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
        if (n > 0) pid = std::strtol(buf, nullptr, 10);
    }
    ::close(fd);
    return pid;
}

void allow_foreground_handoff() {}

void prepare_daemon_process() {
    // Overlays the daemon starts are reaped automatically when they exit.
    std::signal(SIGCHLD, SIG_IGN);
    std::signal(SIGHUP, SIG_IGN);
}

} // namespace screen_ink::sys
