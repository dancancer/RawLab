#include "fake_libgphoto2.h"

#include <gphoto2/gphoto2-version.h>
#include <gphoto2/gphoto2.h>

#include <cstdlib>
#include <cstring>
#include <vector>

struct _GPContext { GPContextCancelFunc cancel = nullptr; void* cancelData = nullptr; };
struct _CameraAbilitiesList {};
struct _GPPortInfo { std::string path; };
struct _GPPortInfoList { _GPPortInfo info; };
struct _CameraList { std::vector<std::pair<std::string, std::string>> items; };
struct _CameraWidget { std::string name, text; int toggle = 0; };
struct _CameraFile { std::string bytes; CameraFileHandler* handler = nullptr; void* handlerData = nullptr; };

namespace {

FakeGphoto2 state;

std::string joined(const char* folder, const char* name) {
    return std::string(folder) == "/" ? std::string("/") + name : std::string(folder) + "/" + name;
}

void fillPath(CameraFilePath* path, const std::string& full) {
    const size_t slash = full.rfind('/');
    std::snprintf(path->folder, sizeof(path->folder), "%s", slash == 0 ? "/" : full.substr(0, slash).c_str());
    std::snprintf(path->name, sizeof(path->name), "%s", full.substr(slash + 1).c_str());
}

int listChildren(const char* folder, CameraList* list, bool wantFolders) {
    list->items.clear();
    const std::string prefix = std::string(folder) == "/" ? "/" : std::string(folder) + "/";
    for (const auto& [path, bytes] : state.files) {
        if (path.compare(0, prefix.size(), prefix) != 0) continue;
        const std::string rest = path.substr(prefix.size());
        const size_t slash = rest.find('/');
        const std::string child = rest.substr(0, slash);
        if ((slash != std::string::npos) != wantFolders) continue;
        if (list->items.empty() || list->items.back().first != child) list->items.push_back({child, {}});
    }
    return GP_OK;
}

}  // namespace

extern "C" {

FakeGphoto2* fake_gphoto2() { return &state; }

const char** gp_library_version(GPVersionVerbosity) {
    static const char* lines[] = {nullptr, nullptr};
    lines[0] = state.version;
    return lines;
}
const char* gp_result_as_string(int) { return "fake error"; }

GPContext* gp_context_new() { return new _GPContext; }
void gp_context_unref(GPContext* context) { delete context; }
void gp_context_set_cancel_func(GPContext* context, GPContextCancelFunc func, void* data) {
    context->cancel = func;
    context->cancelData = data;
}

int gp_abilities_list_new(CameraAbilitiesList** list) { *list = new _CameraAbilitiesList; return GP_OK; }
int gp_abilities_list_free(CameraAbilitiesList* list) { delete list; return GP_OK; }
int gp_abilities_list_load(CameraAbilitiesList*, GPContext*) { return GP_OK; }
int gp_abilities_list_detect(CameraAbilitiesList*, GPPortInfoList*, CameraList* list, GPContext*) {
    list->items = {{"Mass Storage Camera", "disk:/media/usb"}, {"Fake Camera", "usb:250,251"}};
    return GP_OK;
}
int gp_abilities_list_lookup_model(CameraAbilitiesList*, const char*) { return 0; }
int gp_abilities_list_get_abilities(CameraAbilitiesList*, int, CameraAbilities* abilities) {
    *abilities = {};
    abilities->operations = static_cast<CameraOperation>(state.operations);
    std::strcpy(abilities->id, state.driver);
    return GP_OK;
}

int gp_port_info_list_new(GPPortInfoList** list) { *list = new _GPPortInfoList; return GP_OK; }
int gp_port_info_list_free(GPPortInfoList* list) { delete list; return GP_OK; }
int gp_port_info_list_load(GPPortInfoList*) { return GP_OK; }
int gp_port_info_list_lookup_path(GPPortInfoList*, const char*) { return 0; }
int gp_port_info_list_get_info(GPPortInfoList* list, int, GPPortInfo* info) { *info = &list->info; return GP_OK; }

int gp_list_new(CameraList** list) { *list = new _CameraList; return GP_OK; }
int gp_list_free(CameraList* list) { delete list; return GP_OK; }
int gp_list_count(CameraList* list) { return static_cast<int>(list->items.size()); }
int gp_list_get_name(CameraList* list, int index, const char** name) { *name = list->items[index].first.c_str(); return GP_OK; }
int gp_list_get_value(CameraList* list, int index, const char** value) { *value = list->items[index].second.c_str(); return GP_OK; }

int gp_setting_get(char* id, char* key, char* value) {
    const auto it = state.settings.find(std::string(id) + "/" + key);
    if (it == state.settings.end()) return GP_ERROR;
    std::strcpy(value, it->second.c_str());
    return GP_OK;
}
int gp_setting_set(char* id, char* key, char* value) {
    state.settings[std::string(id) + "/" + key] = value;
    return GP_OK;
}

int gp_camera_new(Camera** camera) { *camera = new _Camera{}; return GP_OK; }
int gp_camera_unref(Camera* camera) { delete camera; return GP_OK; }
int gp_camera_set_abilities(Camera*, CameraAbilities) { return GP_OK; }
int gp_camera_get_abilities(Camera*, CameraAbilities* abilities) { return gp_abilities_list_get_abilities(nullptr, 0, abilities); }
int gp_camera_set_port_info(Camera*, GPPortInfo) { return GP_OK; }
int gp_camera_init(Camera*, GPContext*) {
    if (state.initResult >= GP_OK) ++state.openCameras;
    return state.initResult;
}
int gp_camera_exit(Camera*, GPContext*) { --state.openCameras; return GP_OK; }

int gp_camera_get_single_config(Camera*, const char* name, CameraWidget** widget, GPContext*) {
    const std::map<std::string, std::string> texts{
        {"manufacturer", "Fake Corp"}, {"cameramodel", "Fake 1"}, {"serialnumber", "SN42"}, {"viewfinder", ""}};
    const auto it = texts.find(name);
    if (it == texts.end()) return GP_ERROR_BAD_PARAMETERS;
    *widget = new _CameraWidget{name, it->second, state.viewfinder};
    return GP_OK;
}
int gp_camera_set_single_config(Camera*, const char*, CameraWidget* widget, GPContext*) {
    state.viewfinder = widget->toggle;
    return GP_OK;
}
int gp_widget_get_type(CameraWidget* widget, CameraWidgetType* type) {
    *type = widget->name == "viewfinder" ? GP_WIDGET_TOGGLE : GP_WIDGET_TEXT;
    return GP_OK;
}
int gp_widget_get_value(CameraWidget* widget, void* value) {
    *static_cast<const char**>(value) = widget->text.c_str();
    return GP_OK;
}
int gp_widget_set_value(CameraWidget* widget, const void* value) {
    widget->toggle = *static_cast<const int*>(value);
    return GP_OK;
}
int gp_widget_free(CameraWidget* widget) { delete widget; return GP_OK; }

int gp_camera_folder_list_files(Camera*, const char* folder, CameraList* list, GPContext*) { return listChildren(folder, list, false); }
int gp_camera_folder_list_folders(Camera*, const char* folder, CameraList* list, GPContext*) { return listChildren(folder, list, true); }
int gp_camera_file_get_info(Camera*, const char* folder, const char* name, CameraFileInfo* info, GPContext*) {
    const auto it = state.files.find(joined(folder, name));
    if (it == state.files.end()) return GP_ERROR_FILE_NOT_FOUND;
    info->file.fields = static_cast<CameraFileInfoFields>(GP_FILE_INFO_SIZE | GP_FILE_INFO_MTIME);
    info->file.size = it->second.size();
    info->file.mtime = 1700000000;
    return GP_OK;
}
int gp_camera_file_get(Camera*, const char* folder, const char* name, CameraFileType type, CameraFile* file, GPContext* context) {
    const auto it = state.files.find(joined(folder, name));
    if (it == state.files.end()) return GP_ERROR_FILE_NOT_FOUND;
    if (file->handler == nullptr) {
        file->bytes = (type == GP_FILE_TYPE_PREVIEW ? "thumb:" : "") + it->second;
        return GP_OK;
    }
    // 与 ptp2 的分块下载一样，不理会写回调的返回值。
    constexpr size_t kChunk = 1000;
    for (size_t at = 0; at < it->second.size(); at += kChunk) {
        if (state.failDownloadAfter >= 0 && at >= static_cast<size_t>(state.failDownloadAfter)) return GP_ERROR_IO;
        std::string chunk = it->second.substr(at, kChunk);
        uint64_t size = chunk.size();
        (void)file->handler->write(file->handlerData, reinterpret_cast<unsigned char*>(chunk.data()), &size);
        if (context->cancel != nullptr && context->cancel(context, context->cancelData) == GP_CONTEXT_FEEDBACK_CANCEL) {
            state.cancelSeen = true;
            return GP_ERROR_CANCEL;
        }
    }
    return GP_OK;
}
int gp_camera_file_read(Camera*, const char*, const char*, CameraFileType, uint64_t, char*, uint64_t*, GPContext*) {
    return GP_ERROR_NOT_SUPPORTED;
}

int gp_camera_trigger_capture(Camera*, GPContext*) { ++state.triggers; return GP_OK; }
int gp_camera_capture(Camera*, CameraCaptureType, CameraFilePath* path, GPContext*) {
    fillPath(path, state.capturePath);
    return GP_OK;
}
int gp_camera_capture_preview(Camera*, CameraFile* file, GPContext*) { file->bytes = state.preview; return GP_OK; }
int gp_camera_wait_for_event(Camera*, int, CameraEventType* type, void** data, GPContext*) {
    *type = GP_EVENT_TIMEOUT;
    *data = nullptr;
    if (state.events.empty()) return GP_OK;
    const auto [kind, path] = state.events.front();
    state.events.pop_front();
    *type = static_cast<CameraEventType>(kind);
    *data = std::calloc(1, sizeof(CameraFilePath));
    fillPath(static_cast<CameraFilePath*>(*data), path);
    return GP_OK;
}

int gp_file_new(CameraFile** file) { *file = new _CameraFile; return GP_OK; }
int gp_file_new_from_handler(CameraFile** file, CameraFileHandler* handler, void* data) {
    *file = new _CameraFile{{}, handler, data};
    return GP_OK;
}
int gp_file_unref(CameraFile* file) { delete file; return GP_OK; }
int gp_file_get_data_and_size(CameraFile* file, const char** data, unsigned long* size) {
    *data = file->bytes.data();
    *size = file->bytes.size();
    return GP_OK;
}

}  // extern "C"
