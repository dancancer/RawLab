#pragma once

#include "SubjectMaskTypes.h"
#include "../CatalogModels.h"

#include <QImage>

namespace rawlab {

struct SubjectMaskRequest {
    std::string photoPath;
    bool rasterPhoto = false;
    std::string editStateJson;  // subjectPictureState 编出的
    std::string lensDatabasePath;
    sony2fuji_gpu_mode gpuMode = SONY2FUJI_GPU_AUTO;
    SubjectMaskLevel limit = SubjectMaskLevel::Fine;  // 最多用到这一档
    std::array<std::string, kSubjectMaskLevelCount> modelDirectories;
    std::string deviceId;  // 设置里选的 AI 显卡，空表示自动
    SubjectMaskCancel cancelled;

    bool isCancelled() const noexcept { return cancelled && cancelled->load(std::memory_order_acquire); }
};

// 应用逻辑接触核心识别能力的唯一入口，测试用假实现替换后不需要显卡和模型。同步执行，不要在界面线程调用。
class SubjectMaskCore {
public:
    virtual ~SubjectMaskCore() = default;
    virtual SubjectMaskDetection detect(const SubjectMaskRequest& request) = 0;
};

std::shared_ptr<SubjectMaskCore> makeNativeSubjectMaskCore();

// 识别用的调整：保留白平衡、曝光、镜头校正和污点修复，清掉风格、局部调整、裁剪旋转和降噪。
// 单色或极端影调会让识别变差；蒙版坐标在镜头校正之后、裁剪和旋转之前；降噪不移动画面，只会让识别变慢。
DarkroomState subjectPictureState(const DarkroomState& state, const CatalogRepository& catalog);

// 蒙版坐标系里的 8 位 sRGB 图，长边不超过 2048。取消或失败时为空。
QImage renderSubjectPicture(const SubjectMaskRequest& request, QString* errorOut = nullptr);

}  // namespace rawlab
