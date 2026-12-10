// SPDX-License-Identifier: GPL-3.0-or-later

// The host's end of the display link (kernel/display_link.h): the window the library presents
// the panel's pictures into, and each picture's way to the app as the buffer it was drawn in.
//
// The window is an AImageReader's: a buffer queue this process consumes. The library's swapchain
// on it gives each presented frame as an image whose AHardwareBuffer goes to the app, which
// sets it on its panel layer and says when it is off the screen; then the image goes back to
// the queue. Nothing reads or copies a pixel here.
//
// The app listens on a socket this process (adb's shell user) may not connect to, so a relay
// run as the app's user carries the packets: `relay` is its command line, to which the number
// of the inherited socket is appended.
#pragma once
#include <android/hardware_buffer.h>
#include <android/native_window.h>
#include <dlfcn.h>
#include <media/NdkImageReader.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "display_link.h"
#include "reims_vgpu.h"

class DisplayOut {
 public:
  // `say` writes a line of the host's log.
  explicit DisplayOut(void (*say)(const char* fmt, ...)) : say_(say) {}

  bool start(uint32_t width, uint32_t height, const std::string& relay) {
    width_ = width, height_ = height, relay_ = relay;
    const uint64_t usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY;
    media_status_t r = AImageReader_newWithUsage(static_cast<int32_t>(width), static_cast<int32_t>(height),
                                                 AIMAGE_FORMAT_RGBA_8888, usage, kImages, &reader_);
    if (r != AMEDIA_OK || !reader_) {
      say_("the display: no image reader (%d)", r);
      return false;
    }
    AImageReader_ImageListener listener = {this, [](void* ctx, AImageReader*) {
                                             static_cast<DisplayOut*>(ctx)->image_available();
                                           }};
    AImageReader_setImageListener(reader_, &listener);
    if (AImageReader_getWindow(reader_, &window_) != AMEDIA_OK || !window_) {
      say_("the display: the image reader has no window");
      return false;
    }
    std::thread([this] { link_loop(); }).detach();
    return true;
  }

  // The zero-copy start: no image reader and no swapchain. This process allocates a ring of
  // linear RGBA8 buffers and gives the library their dma-bufs (rvg_android_set_buffer_target); the
  // library draws into the one `acquire` names, and `frame` hands over the buffer with a sync file
  // that signals when the GPU is done, which goes on to the app as the frame's fence. No CPU wait,
  // no copy. Returns false where a buffer or its handle cannot be had (nothing is started then).
  bool start_zero_copy(uint32_t width, uint32_t height, const std::string& relay) {
    width_ = width, height_ = height, relay_ = relay;
    using GetHandle = const NativeHandle* (*)(const AHardwareBuffer*);
    GetHandle get_handle = nullptr;
    for (const char* lib : {"libnativewindow.so", "libandroid.so"}) {
      void* h = dlopen(lib, RTLD_NOW);
      void* sym = h ? dlsym(h, "AHardwareBuffer_getNativeHandle") : nullptr;
      if (sym) {
        get_handle = reinterpret_cast<GetHandle>(sym);
        break;
      }
    }
    if (!get_handle) {
      say_("the display: no native handle entry point for a zero-copy ring");
      return false;
    }
    std::vector<int> fds;
    std::vector<uint32_t> strides;
    for (int i = 0; i < kRing; ++i) {
      AHardwareBuffer_Desc want = {};
      want.width = width, want.height = height, want.layers = 1;
      want.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
      want.usage = AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT | AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
                   AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY;
      AHardwareBuffer* buffer = nullptr;
      if (AHardwareBuffer_allocate(&want, &buffer) != 0 || !buffer) {
        say_("the display: no buffer %d for the zero-copy ring", i);
        return false;
      }
      AHardwareBuffer_Desc got = {};
      AHardwareBuffer_describe(buffer, &got);
      const NativeHandle* nh = get_handle(buffer);
      if (!nh || nh->numFds < 1) {
        say_("the display: buffer %d has no dma-buf", i);
        return false;
      }
      ring_.push_back(buffer);
      fds.push_back(nh->data[0]);
      strides.push_back(got.stride * 4);
    }
    state_.assign(ring_.size(), kFree);
    // The library duplicates the fds; the buffers stay allocated here for the process's life.
    if (!rvg_android_set_buffer_target(width, height, static_cast<uint32_t>(ring_.size()), fds.data(), strides.data(),
                                       this, &DisplayOut::acquire_cb, &DisplayOut::frame_cb)) {
      say_("the display: the library refused the zero-copy buffers");
      return false;
    }
    zero_copy_ = true;
    say_("the display: zero-copy ring of %zu buffers, %ux%u", ring_.size(), width, height);
    std::thread([this] { link_loop(); }).detach();
    return true;
  }
  bool zero_copy() const { return zero_copy_; }

  ANativeWindow* window() const { return window_; }
  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }

  // Whether the app shows what is presented now.
  bool showing() {
    std::lock_guard<std::mutex> hold(lock_);
    return link_ >= 0 && showing_;
  }

  // How many pictures the library has drawn into the window so far.
  uint64_t drawn() {
    std::lock_guard<std::mutex> hold(lock_);
    return drawn_;
  }

  // Waits until more than `before` are, `ms` at most: whether one came.
  bool wait_drawn(uint64_t before, int ms) {
    std::unique_lock<std::mutex> hold(lock_);
    return drawn_changed_.wait_for(hold, std::chrono::milliseconds(ms), [&] { return drawn_ > before; });
  }

  // A second's count, for the log: frames sent, and since the start.
  void note_presented() {
    std::lock_guard<std::mutex> hold(lock_);
    ++presented_;
  }

 private:
  // 120 Hz presentation with async release-fence feedback can legitimately keep 5-6 images
  // in flight at once (app/jni/display.c caches up to kBuffers = 16).
  static constexpr int32_t kImages = 8;
  static constexpr int kRing = 4;
  enum : uint8_t { kFree, kDrawing, kHeld };
  struct NativeHandle {
    int version, numFds, numInts, data[0];
  };

  // The library's call: a buffer free to draw into, or -1. None is offered while the app shows nothing.
  static int32_t acquire_cb(void* ctx) { return static_cast<DisplayOut*>(ctx)->acquire(); }
  static void frame_cb(void* ctx, int32_t index, int32_t fd) { static_cast<DisplayOut*>(ctx)->frame(index, fd); }

  int32_t acquire() {
    std::lock_guard<std::mutex> hold(lock_);
    if (link_ < 0 || !showing_) return -1;
    for (size_t i = 0; i < state_.size(); ++i)
      if (state_[i] == kFree) {
        state_[i] = kDrawing;
        return static_cast<int32_t>(i);
      }
    return -1;
  }

  // A drawn buffer, with the sync file of its GPU work (-1: done; -2: never drawn).
  void frame(int32_t index, int32_t fence) {
    std::lock_guard<std::mutex> hold(lock_);
    if (index < 0 || static_cast<size_t>(index) >= ring_.size()) {
      if (fence >= 0) close(fence);
      return;
    }
    if (fence == -2 || link_ < 0 || !showing_) {
      if (fence >= 0) close(fence);
      state_[index] = kFree;
      ++dropped_;
      return;
    }
    if (fence < 0) fence = -1;
    AHardwareBuffer* buffer = ring_[index];
    uint64_t id = 0;
    AHardwareBuffer_getId(buffer, &id);
    bool ok = true;
    if (!sent_.count(id)) {
      AHardwareBuffer_Desc d = {};
      AHardwareBuffer_describe(buffer, &d);
      DisplayPacket p = {kDisplayBuffer, static_cast<uint32_t>(id), static_cast<uint32_t>(id >> 32), d.width,
                         d.height};
      ok = send(link_, &p, sizeof p, MSG_NOSIGNAL) == static_cast<ssize_t>(sizeof p) &&
           AHardwareBuffer_sendHandleToUnixSocket(buffer, link_) == 0;
      if (ok) sent_.insert(id);
    }
    const uint32_t seq = ++seq_;
    if (ok) {
      DisplayPacket p = {kDisplayFrame, static_cast<uint32_t>(id), static_cast<uint32_t>(id >> 32), seq,
                         fence >= 0 ? 1u : 0u};
      iovec iov = {&p, sizeof p};
      msghdr msg = {};
      msg.msg_iov = &iov;
      msg.msg_iovlen = 1;
      alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))] = {};
      if (fence >= 0) {
        msg.msg_control = control;
        msg.msg_controllen = sizeof control;
        cmsghdr* cm = CMSG_FIRSTHDR(&msg);
        cm->cmsg_level = SOL_SOCKET;
        cm->cmsg_type = SCM_RIGHTS;
        cm->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(cm), &fence, sizeof(int));
      }
      ok = sendmsg(link_, &msg, MSG_NOSIGNAL) == static_cast<ssize_t>(sizeof p);
    }
    if (fence >= 0) close(fence);
    if (!ok) {
      state_[index] = kFree;
      ++dropped_;
      return;
    }
    state_[index] = kHeld;
    held_index_[seq] = index;
    ++drawn_;
    drawn_changed_.notify_all();
    ++frames_;
    const double t = now();
    if (!since_) since_ = t;
    if (t - since_ >= 1.0) {
      say_("the display: %u zero-copy frames to the app in %.2f s (%u released, %u dropped)", frames_, t - since_,
           released_, dropped_);
      since_ = t, frames_ = presented_ = released_ = dropped_ = forced_ = 0;
    }
  }

  static double now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  }

  // The reader's thread: a frame the library presented.
  void image_available() {
    std::lock_guard<std::mutex> hold(lock_);
    AImage* image = nullptr;
    int fence = -1;
    media_status_t r = AImageReader_acquireNextImageAsync(reader_, &image, &fence);
    if (r == AMEDIA_IMGREADER_MAX_IMAGES_ACQUIRED && !held_.empty()) {
      // The app holds every image: the oldest goes back, whatever shows it.
      AImage_delete(held_.begin()->second);
      held_.erase(held_.begin());
      ++forced_;
      r = AImageReader_acquireNextImageAsync(reader_, &image, &fence);
    }
    if (r != AMEDIA_OK || !image) {
      if (++failures_ <= 5) say_("the display: no image of a presented frame (%d)", r);
      return;
    }
    ++drawn_;
    drawn_changed_.notify_all();
    AHardwareBuffer* buffer = nullptr;
    if (link_ < 0 || !showing_ || AImage_getHardwareBuffer(image, &buffer) != AMEDIA_OK || !buffer) {
      if (fence >= 0) close(fence);
      AImage_delete(image);
      ++dropped_;
      return;
    }
    uint64_t id = 0;
    AHardwareBuffer_getId(buffer, &id);
    bool ok = true;
    if (!sent_.count(id)) {
      AHardwareBuffer_Desc d = {};
      AHardwareBuffer_describe(buffer, &d);
      DisplayPacket p = {kDisplayBuffer, static_cast<uint32_t>(id), static_cast<uint32_t>(id >> 32), d.width,
                         d.height};
      ok = send(link_, &p, sizeof p, MSG_NOSIGNAL) == static_cast<ssize_t>(sizeof p) &&
           AHardwareBuffer_sendHandleToUnixSocket(buffer, link_) == 0;
      if (ok) sent_.insert(id);
    }
    const uint32_t seq = ++seq_;
    if (ok) {
      DisplayPacket p = {kDisplayFrame, static_cast<uint32_t>(id), static_cast<uint32_t>(id >> 32), seq,
                         fence >= 0 ? 1u : 0u};
      iovec iov = {&p, sizeof p};
      msghdr msg = {};
      msg.msg_iov = &iov;
      msg.msg_iovlen = 1;
      alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))] = {};
      if (fence >= 0) {
        msg.msg_control = control;
        msg.msg_controllen = sizeof control;
        cmsghdr* cm = CMSG_FIRSTHDR(&msg);
        cm->cmsg_level = SOL_SOCKET;
        cm->cmsg_type = SCM_RIGHTS;
        cm->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(cm), &fence, sizeof(int));
      }
      ok = sendmsg(link_, &msg, MSG_NOSIGNAL) == static_cast<ssize_t>(sizeof p);
    }
    if (fence >= 0) close(fence);
    if (!ok) {
      AImage_delete(image);
      ++dropped_;
      return;
    }
    held_[seq] = image;
    ++frames_;
    const double t = now();
    if (!since_) since_ = t;
    if (t - since_ >= 1.0) {
      say_("the display: %u frames to the app in %.2f s (%u presents asked, %u released, %u dropped, %u taken "
          "back, %zu held)",
          frames_, t - since_, presented_, released_, dropped_, forced_, held_.size());
      since_ = t, frames_ = presented_ = released_ = dropped_ = forced_ = 0;
    }
  }

  void forget_link() {  // lock_ held
    for (auto& [seq, image] : held_) AImage_delete(image);
    held_.clear();
    for (auto& [seq, index] : held_index_) state_[index] = kFree;
    held_index_.clear();
    sent_.clear();
    showing_ = false;
  }

  // The relay, for as long as it lives, again and again: the app may come and go.
  void link_loop() {
    for (;;) {
      int sv[2];
      if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) != 0) {
        say_("the display: no socket pair (%s)", strerror(errno));
        return;
      }
      const std::string command = "exec " + relay_ + " " + std::to_string(sv[1]);
      const pid_t pid = fork();
      if (pid == 0) {
        fcntl(sv[1], F_SETFD, 0);
        for (int fd = 3; fd < 1024; ++fd)
          if (fd != sv[1]) close(fd);
        execl("/system/bin/sh", "sh", "-c", command.c_str(), static_cast<char*>(nullptr));
        _exit(127);
      }
      close(sv[1]);
      if (pid < 0) {
        close(sv[0]);
        say_("the display: no relay (%s)", strerror(errno));
        return;
      }
      {
        std::lock_guard<std::mutex> hold(lock_);
        link_ = sv[0];
      }
      for (;;) {
        DisplayPacket p;
        ssize_t n;
        do n = recv(sv[0], &p, sizeof p, 0);
        while (n < 0 && errno == EINTR);
        if (n != static_cast<ssize_t>(sizeof p)) break;
        std::lock_guard<std::mutex> hold(lock_);
        if (p.magic == kDisplayReleased) {
          auto zc = held_index_.find(p.a);
          if (zc != held_index_.end()) {
            state_[zc->second] = kFree;
            held_index_.erase(zc);
            ++released_;
          }
          auto it = held_.find(p.a);
          if (it != held_.end()) {
            AImage_delete(it->second);
            held_.erase(it);
            ++released_;
          }
        } else if (p.magic == kDisplayShowing) {
          const bool showing = p.a != 0;
          if (showing != showing_) say_("the display: the app %s", showing ? "shows it" : "has no surface");
          if (!showing) forget_link();  // (its buffers stay known to it, but cost little to send again)
          showing_ = showing;
        }
      }
      {
        std::lock_guard<std::mutex> hold(lock_);
        if (showing_) say_("the display: the app is gone");
        link_ = -1;
        forget_link();
      }
      close(sv[0]);
      int status = 0;
      waitpid(pid, &status, 0);
      // The relay ends with 0 (this end closed) or 3 (the app went); anything else is a relay
      // that cannot run, or run-as refusing the package.
      if (!WIFEXITED(status) || (WEXITSTATUS(status) != 0 && WEXITSTATUS(status) != 3)) {
        say_("the display: the relay cannot run (%s: status %#x); frames go the panel link's way", relay_.c_str(),
            status);
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
  }

  void (*say_)(const char* fmt, ...);
  uint32_t width_ = 0, height_ = 0;
  std::string relay_;
  AImageReader* reader_ = nullptr;
  ANativeWindow* window_ = nullptr;

  std::mutex lock_;  // all below
  std::condition_variable drawn_changed_;
  uint64_t drawn_ = 0;  // images the library queued
  int link_ = -1;
  bool showing_ = false;
  std::set<uint64_t> sent_;          // the buffers this link's app knows
  std::map<uint32_t, AImage*> held_;  // the frames the app has, by sequence
  bool zero_copy_ = false;
  std::vector<AHardwareBuffer*> ring_;     // zero-copy: the buffers the library draws into
  std::vector<uint8_t> state_;             // each buffer: free, being drawn, or held by the app
  std::map<uint32_t, int> held_index_;     // the frames the app has, by sequence, as ring indices
  uint32_t seq_ = 0;
  double since_ = 0;
  uint32_t frames_ = 0, presented_ = 0, released_ = 0, dropped_ = 0, forced_ = 0, failures_ = 0;
};
