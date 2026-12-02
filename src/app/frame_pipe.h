// Finished frames from the emulation thread to the main thread, and the
// main thread's hold on the emulation (docs/DEVELOPMENT.md, "The thread
// model").
//
// A bounded queue of packets, oldest first; the packets are made once and
// used again. The emulation thread takes a free packet, fills it and hands
// it over (push); the main thread takes them in order (take) and gives each
// back when done with it. The emulation waits only when the queue is full
// (the main thread is that far behind) and while it is held (park). Every
// wait sleeps on a condition variable: no thread spins.
//
// park() holds the emulation between two frames, where on_frame is, and
// returns once it is held: the main thread may then change the console (the
// menu, a setting, pause), as it did when both ran on one thread.
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>

namespace bd::app {

template <typename Packet>
class FramePipe {
 public:
  explicit FramePipe(std::size_t depth) : depth_(depth < 1 ? 1 : depth) {}
  FramePipe(const FramePipe&) = delete;
  FramePipe& operator=(const FramePipe&) = delete;

  // The emulation thread.

  // Between two frames: waits while the main thread holds the emulation.
  // False once it is to stop.
  bool between_frames() {
    std::unique_lock<std::mutex> lock(mutex_);
    hold(lock);
    return !stopping_;
  }
  // Whether it was held since the last call (the time held is no frame's).
  bool was_held() {
    std::lock_guard<std::mutex> lock(mutex_);
    const bool was = was_held_;
    was_held_ = false;
    return was;
  }
  // A packet to fill: one given back, or a new one.
  Packet& free_packet() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (free_.empty()) {
      all_.push_back(std::make_unique<Packet>());
      return *all_.back();
    }
    Packet* p = free_.back();
    free_.pop_back();
    return *p;
  }
  // Hands `packet` over, once there is room (held meanwhile if asked).
  // False if it is to stop: the packet is not handed over.
  bool push(Packet& packet) {
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
      hold(lock);
      if (stopping_ || queue_.size() < depth_) break;
      ++full_waits_;
      changed_.wait(lock, [&] { return stopping_ || park_asked_ || queue_.size() < depth_; });
    }
    if (stopping_) {
      free_.push_back(&packet);
      return false;
    }
    queue_.push_back(&packet);
    ++pushed_;
    changed_.notify_all();
    return true;
  }
  // The emulation has ended: no more packets come.
  void end() {
    std::lock_guard<std::mutex> lock(mutex_);
    ended_ = true;
    changed_.notify_all();
  }

  // The main thread.

  // Before an emulation thread starts: none ended or stopping, none held.
  void restart() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (Packet* p : queue_) free_.push_back(p);
    queue_.clear();
    park_asked_ = parked_ = was_held_ = stopping_ = ended_ = false;
  }

  // The oldest packet handed over, or null.
  Packet* take() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (queue_.empty()) return nullptr;
    Packet* p = queue_.front();
    queue_.pop_front();
    changed_.notify_all();
    return p;
  }
  void give_back(Packet* packet) {
    if (packet == nullptr) return;
    std::lock_guard<std::mutex> lock(mutex_);
    free_.push_back(packet);
  }
  // Sleeps until a packet is there, the emulation ended, or `most` passed.
  // Whether a packet is there.
  bool wait(std::chrono::nanoseconds most) {
    std::unique_lock<std::mutex> lock(mutex_);
    changed_.wait_for(lock, most, [&] { return !queue_.empty() || ended_; });
    return !queue_.empty();
  }
  std::size_t waiting() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return queue_.size();
  }
  // Holds the emulation between two frames; returns once it is held (or
  // has ended).
  void park() {
    std::unique_lock<std::mutex> lock(mutex_);
    park_asked_ = true;
    changed_.notify_all();
    changed_.wait(lock, [&] { return parked_ || ended_; });
  }
  void unpark() {
    std::lock_guard<std::mutex> lock(mutex_);
    park_asked_ = false;
    changed_.notify_all();
  }
  bool parked() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return parked_;
  }
  // The emulation is to stop at its next frame (and is let go if held).
  void stop() {
    std::lock_guard<std::mutex> lock(mutex_);
    stopping_ = true;
    changed_.notify_all();
  }
  bool ended() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ended_;
  }
  // Counts, for tests and the log: packets handed over, and times the
  // emulation found the queue full.
  std::uint64_t pushed() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return pushed_;
  }
  std::uint64_t full_waits() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return full_waits_;
  }

 private:
  void hold(std::unique_lock<std::mutex>& lock) {
    if (!park_asked_ || stopping_) return;
    parked_ = true;
    was_held_ = true;
    changed_.notify_all();
    changed_.wait(lock, [&] { return !park_asked_ || stopping_; });
    parked_ = false;
  }

  const std::size_t depth_;
  mutable std::mutex mutex_;
  std::condition_variable changed_;
  std::vector<std::unique_ptr<Packet>> all_;
  std::vector<Packet*> free_;
  std::deque<Packet*> queue_;
  bool park_asked_ = false, parked_ = false, was_held_ = false, stopping_ = false, ended_ = false;
  std::uint64_t pushed_ = 0, full_waits_ = 0;
};

}  // namespace bd::app
