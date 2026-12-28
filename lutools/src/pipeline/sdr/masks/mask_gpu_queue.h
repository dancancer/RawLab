#pragma once

#include <functional>
#include <mutex>

namespace sony2fuji::subject {

// 两张图同时识别会占两份内存，所以“选择主体”和“选择物体”排同一个队。排队时也能取消：
// 返回的锁没有拿到（为 false），就是等的时候 cancelled 返回了真。
std::unique_lock<std::timed_mutex> waitForMaskGpu(const std::function<bool()>& cancelled);

}
