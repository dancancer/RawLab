#pragma once

#include "CameraTypes.h"

#include <gphoto2/gphoto2-version.h>
#include <gphoto2/gphoto2.h>

namespace rawlab {

// 用到的全部 libgphoto2 函数。类型取自系统头文件，运行时才用 dlopen 解析：
// 没装 libgphoto2 的机器仍能启动 RawLab。没有列入任何删除或上传函数。
#define RAWLAB_GPHOTO_FUNCTIONS(X) \
    X(gp_library_version) \
    X(gp_result_as_string) \
    X(gp_context_new) \
    X(gp_context_unref) \
    X(gp_context_set_cancel_func) \
    X(gp_abilities_list_new) \
    X(gp_abilities_list_free) \
    X(gp_abilities_list_load) \
    X(gp_abilities_list_detect) \
    X(gp_abilities_list_lookup_model) \
    X(gp_abilities_list_get_abilities) \
    X(gp_port_info_list_new) \
    X(gp_port_info_list_free) \
    X(gp_port_info_list_load) \
    X(gp_port_info_list_lookup_path) \
    X(gp_port_info_list_get_info) \
    X(gp_list_new) \
    X(gp_list_free) \
    X(gp_list_count) \
    X(gp_list_get_name) \
    X(gp_list_get_value) \
    X(gp_setting_get) \
    X(gp_setting_set) \
    X(gp_camera_new) \
    X(gp_camera_unref) \
    X(gp_camera_set_abilities) \
    X(gp_camera_get_abilities) \
    X(gp_camera_set_port_info) \
    X(gp_camera_init) \
    X(gp_camera_exit) \
    X(gp_camera_get_single_config) \
    X(gp_camera_set_single_config) \
    X(gp_widget_get_value) \
    X(gp_widget_set_value) \
    X(gp_widget_get_type) \
    X(gp_widget_free) \
    X(gp_camera_folder_list_files) \
    X(gp_camera_folder_list_folders) \
    X(gp_camera_file_get_info) \
    X(gp_camera_file_get) \
    X(gp_camera_file_read) \
    X(gp_camera_trigger_capture) \
    X(gp_camera_capture) \
    X(gp_camera_capture_preview) \
    X(gp_camera_wait_for_event) \
    X(gp_file_new) \
    X(gp_file_new_from_handler) \
    X(gp_file_unref) \
    X(gp_file_get_data_and_size)

struct GphotoLibrary {
#define RAWLAB_GPHOTO_MEMBER(name) decltype(&::name) name = nullptr;
    RAWLAB_GPHOTO_FUNCTIONS(RAWLAB_GPHOTO_MEMBER)
#undef RAWLAB_GPHOTO_MEMBER

    // 失败后可以再次调用：用户可能刚装好 libgphoto2。成功后不再卸载，驱动插件会留下线程和全局状态。
    CameraError load(const char* soname);
};

}  // namespace rawlab
