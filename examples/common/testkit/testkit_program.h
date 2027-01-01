// The console as a program on stdin and stdout, so that the hardware test runner can test it on a PC (--program). Not for a board.
#pragma once

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <random>
#include <thread>

#include "testkit_console.h"

namespace testkit {

/// Looks like an ESP32-S3 with Arduino, in real time. A chip model with its own clock overrides now() and sleep(), a test of
/// wrong output overrides write(). Make one, it lives until the end of the program.
class ProgramPort : public Port {
 public:
  ProgramPort() {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    framework = "arduino";
    frameworkVersion = "3.3.11";
    target = "esp32s3";
    for (size_t i = 0; i < 6; ++i) board[i] = "a1b2c3"[i];
    std::thread([this] {
      for (int c; (c = std::getchar()) != EOF;) {
        const std::lock_guard<std::mutex> lock(mutex_);
        typed_.push_back(c);
        if (c == '\n') more_.notify_one();
      }
      const std::lock_guard<std::mutex> lock(mutex_);
      isClosed_ = true;
      more_.notify_one();
    }).detach();
  }
  ProgramPort(const ProgramPort&) = delete;
  ProgramPort& operator=(const ProgramPort&) = delete;
  virtual ~ProgramPort() = default;
  int read() override {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (typed_.empty()) return NONE;
    const int c = typed_.front();
    typed_.pop_front();
    busyAt_ = Clock::now();
    return c;
  }
  size_t write(const char* data, size_t size) override {
    busyAt_ = Clock::now();
    return std::fwrite(data, 1, size, stdout);
  }
  uint32_t now() override {
    return static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count());
  }
  void sleep() override {
    std::fflush(stdout);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  uint32_t random() override { return std::random_device()(); }

  /// The loop: calls poll() until stdin is closed and the console has nothing more to say, then ends the program.
  template <class Poll>
  [[noreturn]] void run(Poll poll) {
    while (!hasEnded()) poll();
    std::fflush(stdout);
    std::_Exit(0);
  }

 protected:
  /// For sleep() of a model whose time does not pass while the console waits for a command: at most 1 ms, less if a line comes.
  void waitForLine() {
    std::unique_lock<std::mutex> lock(mutex_);
    more_.wait_for(lock, std::chrono::milliseconds(1), [this] { return isClosed_ || !typed_.empty(); });
  }

 private:
  using Clock = std::chrono::steady_clock;
  bool hasEnded() {
    const std::lock_guard<std::mutex> lock(mutex_);
    return isClosed_ && typed_.empty() && Clock::now() - busyAt_ > std::chrono::milliseconds(300);
  }

  std::mutex mutex_;
  std::condition_variable more_;
  std::deque<int> typed_;
  Clock::time_point busyAt_ = Clock::now();
  bool isClosed_ = false;
};

}  // namespace testkit
