#include "paperboat/core/process.hpp"
#include "paperboat/toolkit/installer.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <poll.h>
#include <sys/stat.h>
#ifdef __linux__
#include <sys/syscall.h>  // SYS_close_range
#endif
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/sysctl.h>  // KERN_PROCARGS2
#endif

extern char** environ;

namespace paperboat::core {
namespace {

namespace fs = std::filesystem;

static std::atomic<pid_t> g_active_child_pgid{0};
// The children background run_streams run now (each its own process group, by its pid): end_background's.
static std::array<std::atomic<pid_t>, 64> g_background{};

void signal_handler(int sig) {
  pid_t pgid = g_active_child_pgid.load();
  if (pgid > 1) {
    kill(-pgid, sig);
  }
  toolkit::end_paperboat_ask();  // it stands in for the installer's handler meanwhile: a paperboat being asked ends too
}

using Env = std::vector<std::pair<std::string, std::string>>;

// Build environment vector for execvpe / execve: `custom_env` first, then every inherited
// variable it doesn't override.
std::vector<std::string> prepare_env(const Env& custom_env) {
  std::vector<std::string> env_strings;
  std::vector<std::string> overridden;
  for (const auto& [k, v] : custom_env) {
    overridden.push_back(k);
    env_strings.push_back(k + "=" + v);
  }

  if (environ) {
    for (char** env = environ; *env != nullptr; ++env) {
      std::string entry = *env;
      auto eq = entry.find('=');
      if (eq != std::string::npos && std::ranges::find(overridden, entry.substr(0, eq)) == overridden.end()) {
        env_strings.push_back(entry);
      }
    }
  }
  return env_strings;
}

std::string trim_trailing_newlines(std::string_view s) {
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) {
    s.remove_suffix(1);
  }
  return std::string(s);
}

void process_buffer_lines(std::string& buffer, std::string_view stream_name, const ProcessOutputCallback& cb) {
  std::size_t pos = 0;
  while ((pos = buffer.find('\n')) != std::string::npos) {
    std::string line = buffer.substr(0, pos);
    while (!line.empty() && line.back() == '\r') line.pop_back();
    if (cb) cb(stream_name, line);
    buffer.erase(0, pos + 1);
  }
}

// In a forked child: move to `cwd`, then replace the process with `args`. Never returns.
[[noreturn]] void exec_child(const std::vector<std::string>& args, const fs::path& cwd, const Env& env) {
  if (!cwd.empty()) {
    std::error_code ec;
    fs::current_path(cwd, ec);
  }

  std::vector<std::string> env_strings = prepare_env(env);
  std::vector<char*> envp;
  envp.reserve(env_strings.size() + 1);
  for (auto& s : env_strings) envp.push_back(s.data());
  envp.push_back(nullptr);

  std::vector<char*> argv;
  argv.reserve(args.size() + 1);
  for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
  argv.push_back(nullptr);

#ifdef __APPLE__
  // macOS has no execvpe: we are the forked child, so swap in the new environment and let
  // execvp search PATH
  environ = envp.data();
  execvp(argv[0], argv.data());
#else
  execvpe(argv[0], argv.data(), envp.data());
#endif
  _exit(127);
}

// In a forked child before exec: close every descriptor but 0, 1 and 2. A child holds nothing of ours else: not a
// server's listening socket (it would outlive the server), not a connection the server answered and closed (the
// browser sends its next request on it, and nothing answers while the child runs: #282's install progress).
void close_inherited() {
#if defined(__linux__) && defined(SYS_close_range)
  if (::syscall(SYS_close_range, 3U, ~0U, 0U) == 0) return;  // Linux 5.9+; else one at a time
#endif
  const long most = std::min(sysconf(_SC_OPEN_MAX), 65536L);
  for (int fd = 3; fd < most; ++fd) close(fd);
}

// The code a waitpid status reports: the exit status, or 128 + the signal; else `fallback`.
int exit_code_of(int status, int fallback) {
  if (WIFEXITED(status)) return WEXITSTATUS(status);
  if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
  return fallback;
}

struct Pipes {
  int out = -1;
  int err = -1;
};

// Fork `args` in its own process group with stdout and stderr on pipes. Returns the child
// pid and the read ends (non-blocking), or -1.
// A pipe whose ends are close-on-exec from the start: pipe2 where there is one (Linux), else as soon after as can be.
bool cloexec_pipe(int fds[2]) {
#ifdef __linux__
  return pipe2(fds, O_CLOEXEC) == 0;
#else
  if (pipe(fds) != 0) return false;
  fcntl(fds[0], F_SETFD, FD_CLOEXEC);
  fcntl(fds[1], F_SETFD, FD_CLOEXEC);
  return true;
#endif
}

// `in`: the write end of a pipe its stdin reads (else its stdin is the parent's).
pid_t spawn_piped(const std::vector<std::string>& args, const fs::path& cwd, const Env& env, Pipes& pipes,
                  int* in = nullptr) {
  int pipe_out[2];
  int pipe_err[2];
  int pipe_in[2] = {-1, -1};
  // every end close-on-exec from its making (dup2 onto 0, 1, 2 clears it for this child's): a child another thread
  // forks meanwhile holds none of them, so it can't keep a pipe open past this one's end or its timeout
  if (!cloexec_pipe(pipe_out) || !cloexec_pipe(pipe_err) || (in && !cloexec_pipe(pipe_in))) return -1;

  pid_t pid = fork();
  if (pid < 0) {
    close(pipe_out[0]);
    close(pipe_out[1]);
    close(pipe_err[0]);
    close(pipe_err[1]);
    if (in) close(pipe_in[0]), close(pipe_in[1]);
    return -1;
  }

  if (pid == 0) {
    // Put child and all descendants into a new process group
    setpgid(0, 0);
    close(pipe_out[0]);
    close(pipe_err[0]);
    if (in) dup2(pipe_in[0], STDIN_FILENO);
    dup2(pipe_out[1], STDOUT_FILENO);
    dup2(pipe_err[1], STDERR_FILENO);
    close(pipe_out[1]);
    close(pipe_err[1]);
    close_inherited();
    exec_child(args, cwd, env);
  }

  close(pipe_out[1]);
  close(pipe_err[1]);
  if (in) close(pipe_in[0]), *in = pipe_in[1];
  fcntl(pipe_out[0], F_SETFL, O_NONBLOCK);
  fcntl(pipe_err[0], F_SETFL, O_NONBLOCK);
  pipes = {.out = pipe_out[0], .err = pipe_err[0]};
  return pid;
}

// Read both pipes until both close. Each round: `before()` (false stops), a poll of up to
// 100 ms, each chunk read to `on_data` (stream 0 stdout, 1 stderr), then `after()` (false
// stops). Closes the pipes.
void pump(Pipes pipes, const std::function<bool()>& before, const std::function<void(int, std::string_view)>& on_data,
          const std::function<bool()>& after) {
  std::array<pollfd, 2> fds{};
  fds[0].fd = pipes.out;
  fds[0].events = POLLIN;
  fds[1].fd = pipes.err;
  fds[1].events = POLLIN;
  const std::array<int, 2> owned{pipes.out, pipes.err};
  std::array<bool, 2> closed{false, false};

  std::array<char, 4096> buf{};
  while (!closed[0] || !closed[1]) {
    if (!before()) break;

    int ret = poll(fds.data(), 2, 100);
    if (ret < 0 && errno == EINTR) continue;

    if (ret > 0) {
      for (int i = 0; i < 2; ++i) {
        const auto at = static_cast<std::size_t>(i);
        if (!closed[at] && (fds[at].revents & POLLIN)) {
          ssize_t n = read(owned[at], buf.data(), buf.size());
          if (n > 0) on_data(i, {buf.data(), static_cast<std::size_t>(n)});
        }
        if (!closed[at] && (fds[at].revents & (POLLHUP | POLLERR))) {
          ssize_t n = 0;
          while ((n = read(owned[at], buf.data(), buf.size())) > 0) {
            on_data(i, {buf.data(), static_cast<std::size_t>(n)});
          }
          close(owned[at]);
          closed[at] = true;
          fds[at].fd = -1;
        }
      }
    }

    if (!after()) break;
  }

  for (std::size_t i = 0; i < 2; ++i) {
    if (!closed[i]) close(owned[i]);
  }
}

// Wait up to `timeout_ms` for `alive()` to turn false; past it, `signal(SIGKILL)`.
bool wait_or_kill(const std::function<bool()>& alive, const std::function<void(int)>& signal, int timeout_ms) {
  auto start = std::chrono::steady_clock::now();
  while (alive()) {
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    if (elapsed.count() >= timeout_ms) {
      signal(SIGKILL);
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      return !alive();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return true;
}

}  // namespace

ProcessResult ProcessRunner::run_sync(const std::vector<std::string>& args, const fs::path& cwd, const Env& env,
                                      std::chrono::milliseconds timeout, const std::optional<std::string>& input) {
  ProcessResult result;
  if (args.empty()) return result;

  Pipes pipes;
  int in = -1;
  pid_t pid = spawn_piped(args, cwd, env, pipes, input ? &in : nullptr);
  if (pid < 0) {
    result.exit_code = -1;
    return result;
  }
  // its stdin fed beside the pump (a pipe holds 64 KiB: a bigger input waits for it to read); a child that stops
  // reading ends it (EPIPE, its SIGPIPE held off this thread). macOS may send that SIGPIPE to the whole process, so
  // there the pipe raises none (#371).
#ifdef F_SETNOSIGPIPE
  if (input) fcntl(in, F_SETNOSIGPIPE, 1);
#endif
  std::thread feed;
  if (input)
    feed = std::thread([in, &text = *input] {
      sigset_t pipe_sig;
      sigemptyset(&pipe_sig);
      sigaddset(&pipe_sig, SIGPIPE);
      pthread_sigmask(SIG_BLOCK, &pipe_sig, nullptr);
      for (std::size_t at = 0; at < text.size();) {
        const ssize_t n = write(in, text.data() + at, text.size() - at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        at += static_cast<std::size_t>(n);
      }
      close(in);
    });

  auto start_time = std::chrono::steady_clock::now();
  pump(
      pipes,
      [&] {
        if (timeout.count() > 0) {
          auto elapsed =
              std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start_time);
          if (elapsed >= timeout) {
            result.timed_out = true;
            kill_pgid(pid, SIGKILL, 500);
            return false;
          }
        }
        return true;
      },
      [&](int stream, std::string_view chunk) {
        (stream == 0 ? result.stdout_text : result.stderr_text).append(chunk);
      },
      [&] {
        int status = 0;
        if (waitpid(pid, &status, WNOHANG) == pid) result.exit_code = exit_code_of(status, result.exit_code);
        return true;
      });

  int status = 0;
  if (waitpid(pid, &status, 0) == pid) result.exit_code = exit_code_of(status, result.exit_code);
  if (feed.joinable()) feed.join();
  return result;
}

int ProcessRunner::run_stream(const std::vector<std::string>& args, const fs::path& cwd, const Env& env,
                              ProcessOutputCallback on_output, std::stop_token stop, bool background) {
  if (args.empty()) return -1;

  Pipes pipes;
  pid_t pid = spawn_piped(args, cwd, env, pipes);
  if (pid < 0) return -1;

  // the foreground forwards this process's signals to the child meanwhile; the background lists it instead, so a
  // server's own handler stays its own (a SIGTERM to it once went to the install, and the server ran on: #282)
  struct sigaction sa_int{}, sa_term{}, old_int{}, old_term{};
  std::atomic<pid_t>* listed = nullptr;
  if (background) {
    for (auto& slot : g_background) {
      pid_t none = 0;
      if (slot.compare_exchange_strong(none, pid)) {
        listed = &slot;
        break;
      }
    }
  } else {
    g_active_child_pgid.store(pid);
    sa_int.sa_handler = signal_handler;
    sigemptyset(&sa_int.sa_mask);
    sa_term.sa_handler = signal_handler;
    sigemptyset(&sa_term.sa_mask);
    sigaction(SIGINT, &sa_int, &old_int);
    sigaction(SIGTERM, &sa_term, &old_term);
  }

  int status = 0;
  bool reaped = false;
  std::array<std::string, 2> line_bufs;  // stdout, stderr: the part after the last newline
  constexpr std::array<std::string_view, 2> names{"stdout", "stderr"};
  pump(
      pipes,
      [&] {
        if (stop.stop_requested()) {
          kill_pgid(pid, SIGTERM, 1000);
          return false;
        }
        return true;
      },
      [&](int stream, std::string_view chunk) {
        const auto at = static_cast<std::size_t>(stream);
        line_bufs[at].append(chunk);
        process_buffer_lines(line_bufs[at], names[at], on_output);
      },
      [&] {
        if (waitpid(pid, &status, WNOHANG) != pid) return true;
        reaped = true;  // keep its status: a second waitpid would find no child
        return false;
      });

  // Drain remaining buffers
  for (std::size_t i = 0; i < 2; ++i) {
    if (!line_bufs[i].empty() && on_output) on_output(names[i], trim_trailing_newlines(line_bufs[i]));
  }

  // Clean termination of process group
  kill_pgid(pid, SIGTERM, 1000);

  if (!reaped) reaped = waitpid(pid, &status, 0) == pid;
  const int exit_code = reaped ? exit_code_of(status, -1) : -1;

  if (listed) {
    listed->store(0);
  } else if (!background) {
    g_active_child_pgid.store(0);
    sigaction(SIGINT, &old_int, nullptr);
    sigaction(SIGTERM, &old_term, nullptr);
  }

  return exit_code;
}

void ProcessRunner::end_background() {
  for (auto& slot : g_background)
    if (const pid_t pid = slot.load(); pid > 1) kill(-pid, SIGTERM);  // its group: the CLI and what it started
}

int ProcessRunner::run_detached(const std::vector<std::string>& args, const fs::path& cwd, const Env& env,
                                const fs::path& log_file) {
  if (args.empty()) return -1;

  pid_t pid = fork();
  if (pid < 0) return -1;
  if (pid > 0) {
    // Parent returns child pid
    return pid;
  }

  // Child: a session of its own, detached from the terminal
  setsid();

  int devnull = open("/dev/null", O_RDONLY);
  if (devnull >= 0) {
    dup2(devnull, STDIN_FILENO);
    close(devnull);
  }

  int out_fd = -1;
  if (!log_file.empty()) {
    std::error_code ec;
    fs::create_directories(log_file.parent_path(), ec);
    out_fd = open(log_file.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW,
                  0600);  // never through a planted link (#176)
  }
  if (out_fd < 0) {
    out_fd = open("/dev/null", O_WRONLY);
  }

  if (out_fd >= 0) {
    dup2(out_fd, STDOUT_FILENO);
    dup2(out_fd, STDERR_FILENO);
    close(out_fd);
  }
  close_inherited();  // nothing else is inherited: a server's listening socket would outlive it in the detached process

  exec_child(args, cwd, env);
}

bool ProcessRunner::is_alive(int pid) {
  if (pid <= 0) return false;
  // a child of ours that exited and nobody waited for (a zombie) still takes signals. Looked at, never reaped
  // (WNOWAIT): its exit status stays for whoever waits for it, and its pid for whoever signals it later. The code is
  // read, as macOS also answers for a child that is only stopped (simplicial#599).
  siginfo_t child{};
  if (waitid(P_PID, static_cast<id_t>(pid), &child, WEXITED | WNOHANG | WNOWAIT) == 0 && child.si_pid == pid &&
      (child.si_code == CLD_EXITED || child.si_code == CLD_KILLED || child.si_code == CLD_DUMPED))
    return false;
  return kill(pid, 0) == 0;
}

bool ProcessRunner::kill_pid(int pid, int sig, int timeout_ms) {
  if (!is_alive(pid)) return true;
  kill(pid, sig);
  return wait_or_kill([pid] { return is_alive(pid); }, [pid](int s) { kill(pid, s); }, timeout_ms);
}

bool ProcessRunner::kill_pgid(int pgid, int sig, int timeout_ms) {
  if (pgid <= 1) return true;
  kill(-pgid, sig);
  return wait_or_kill([pgid] { return kill(-pgid, 0) == 0; }, [pgid](int s) { kill(-pgid, s); }, timeout_ms);
}

std::string ProcessRunner::read_cmdline(int pid) {
  if (pid <= 0) return {};
#ifdef __APPLE__
  // no /proc on macOS: KERN_PROCARGS2 gives argc, the exec path, padding NULs, then argv
  int mib[3] = {CTL_KERN, KERN_PROCARGS2, pid};
  int argmax_mib[2] = {CTL_KERN, KERN_ARGMAX};
  int argmax = 0;
  std::size_t len = sizeof(argmax);
  if (sysctl(argmax_mib, 2, &argmax, &len, nullptr, 0) != 0 || argmax <= 0) return {};
  std::string buf(static_cast<std::size_t>(argmax), '\0');
  len = buf.size();
  if (sysctl(mib, 3, buf.data(), &len, nullptr, 0) != 0 || len < sizeof(int)) return {};
  int argc = 0;
  std::memcpy(&argc, buf.data(), sizeof(argc));
  std::size_t i = sizeof(argc);
  while (i < len && buf[i] != '\0') ++i;  // the exec path
  while (i < len && buf[i] == '\0') ++i;  // its padding
  std::string cmd;
  for (int n = 0; n < argc && i < len; ++n) {
    const std::size_t end = buf.find('\0', i);
    if (!cmd.empty()) cmd += ' ';
    cmd.append(buf, i, (end == std::string::npos ? len : end) - i);
    if (end == std::string::npos) break;
    i = end + 1;
  }
  return cmd;
#else
  std::ifstream f("/proc/" + std::to_string(pid) + "/cmdline");
  if (!f) return {};
  std::string cmd;
  char c;
  while (f.get(c)) {
    if (c == '\0') cmd += ' ';
    else cmd += c;
  }
  while (!cmd.empty() && cmd.back() == ' ') cmd.pop_back();
  return cmd;
#endif
}

}  // namespace paperboat::core
