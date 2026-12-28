#pragma once

#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

namespace sony2fuji::ai {

// 运行期间在另一个线程上反复问要不要停，要停时叫一次 stop。析构时立即结束，不等下一次轮询。
class StopWatch {
public:
    StopWatch(std::function<void()> stop, const std::function<bool()>& shouldStop)
        : thread_([this, stop = std::move(stop), &shouldStop] {
              std::unique_lock<std::mutex> lock(mutex_);
              while (!wake_.wait_for(lock, std::chrono::milliseconds(50), [this] { return done_; })) {
                  if (!shouldStop()) continue;
                  stopped_ = true;
                  stop();
                  return;
              }
          }) {}
    ~StopWatch() { finish(); }
    // 返回它有没有叫过停。
    bool finish() {
        if (thread_.joinable()) {
            { std::lock_guard<std::mutex> lock(mutex_); done_ = true; }
            wake_.notify_all();
            thread_.join();
        }
        return stopped_;
    }

private:
    std::mutex mutex_;
    std::condition_variable wake_;
    bool done_ = false, stopped_ = false;
    std::thread thread_;  // 最后声明：线程启动时其余成员已经就绪
};
}
