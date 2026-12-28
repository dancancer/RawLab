#pragma once

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace rawlab {

// 检测显卡、下载安装、删除模型和处理照片共用的串行后台线程。
// 串行保证删除模型时不会有已取消但仍在收尾的处理任务占用模型文件。
class AiTaskQueue {
public:
    AiTaskQueue();
    ~AiTaskQueue();  // 丢弃排队任务，等待正在执行的任务结束；调用方要先置位取消标记

    AiTaskQueue(const AiTaskQueue&) = delete;
    AiTaskQueue& operator=(const AiTaskQueue&) = delete;

    void post(std::function<void()> task);

private:
    void run();

    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<std::function<void()>> tasks_;
    bool stopping_ = false;
    std::thread thread_;
};

}  // namespace rawlab
