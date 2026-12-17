// The signal test's own process (toolkit_install_test.cpp): its SIGTERM handler, counting, is in place before the
// installer's, which chains to it. One thread asks paperboat over and over (each ask a new spawn: a new PAPERBOAT_HOME
// each time, so nothing is kept); another sends SIGTERM to this process, at random moments, and waits for this
// handler to see each one before the next. A signal that falls into the spawn window and is lost never comes back.
// usage: toolkit_signal_probe <fake paperboat> <work folder> <asks>; prints "<signals sent> <lost>", exits 1 if any lost.
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <random>
#include <string>
#include <thread>

#include <unistd.h>

#include "paperboat/toolkit/installer.hpp"

namespace {
std::atomic<int> handled{0};
void count(int) { ++handled; }
}  // namespace

int main(int argc, char** argv) {
  if (argc != 4) return 2;
  struct sigaction sa{};
  sa.sa_handler = count;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGTERM, &sa, nullptr);
  setenv("PAPERBOAT_BIN", argv[1], 1);
  const std::filesystem::path dir = argv[2];
  const int asks = std::atoi(argv[3]);
  std::atomic<bool> done{false};
  int sent = 0, lost = 0;
  std::thread hammer([&] {
    std::mt19937 rng(std::random_device{}());
    while (!done) {
      const int before = handled;
      kill(getpid(), SIGTERM);
      ++sent;
      const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
      while (handled == before && std::chrono::steady_clock::now() < until) std::this_thread::yield();
      if (handled == before) ++lost;
      std::this_thread::sleep_for(std::chrono::microseconds(rng() % 200));
    }
  });
  for (int i = 0; i < asks; ++i) {
    setenv("PAPERBOAT_HOME", (dir / ("home-" + std::to_string(i))).c_str(), 1);
    paperboat::toolkit::list_toolkit_versions("none", dir);
  }
  done = true;
  hammer.join();
  std::printf("%d %d\n", sent, lost);
  return lost ? 1 : 0;
}
