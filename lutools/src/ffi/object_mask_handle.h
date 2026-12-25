#pragma once

#include "pipeline/sdr/masks/object_mask_session.h"

#include <memory>

// C 接口里那个不透明的会话。单独成一个头文件，测试才能把替身会话交给 C 接口。
struct sony2fuji_object_session {
    std::unique_ptr<sony2fuji::object::Session> session;
};
