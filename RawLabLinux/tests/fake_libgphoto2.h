#pragma once

#include <deque>
#include <map>
#include <string>
#include <utility>

// 冒充 libgphoto2 的动态库，用来让真实的 GphotoUsbTransport 走到没有相机时到不了的分支。
// 函数签名来自系统头文件，由编译器核对。
struct FakeGphoto2 {
    const char* version = "2.5.31";
    const char* driver = "PTP";  // CameraAbilities::id
    int initResult = 0;
    int operations = 0;
    std::map<std::string, std::string> settings;       // "ptp2/capturetarget" → 值
    std::map<std::string, std::string> files;          // 完整路径 → 内容
    std::deque<std::pair<int, std::string>> events;    // CameraEventType，完整路径
    std::string capturePath;                           // gp_camera_capture 返回的文件
    std::string preview;
    long failDownloadAfter = -1;                       // 发出这么多字节后返回 GP_ERROR_IO
    bool cancelSeen = false;
    int viewfinder = 1;
    int triggers = 0;
    int openCameras = 0;
};

// 动态库导出 "fake_gphoto2" 返回控制块。
using FakeGphoto2Accessor = FakeGphoto2* (*)();
