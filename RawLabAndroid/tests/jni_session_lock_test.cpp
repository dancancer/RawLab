#include "../app/src/main/cpp/jni_internal.h"
#include "sony2fuji/ffi/sony2fuji_auto_adjust.h"
#include "base/gpu_memory_budget.h"
#include <spng.h>
#include <lcms2.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include <fcntl.h>
#include <unistd.h>

extern "C" {
jlong JNICALL Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(JNIEnv*, jobject, jint);
void JNICALL Java_com_rawlab_android_engine_NativeMemoryHintBridge_nativeSetMemoryHint(
    JNIEnv*, jclass, jlong, jlong, jlong, jboolean, jint);
void JNICALL Java_com_rawlab_android_engine_NativeMemoryHintBridge_nativeSetTrimLevel(
    JNIEnv*, jclass, jint);
void JNICALL Java_com_rawlab_android_engine_NativeMemoryHintBridge_nativeClearMemoryHint(
    JNIEnv*, jclass);
void JNICALL Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(JNIEnv*, jobject, jlong);
jlong JNICALL Java_com_rawlab_android_engine_NativeProcessor_nativeCancellationGeneration(JNIEnv*, jobject, jlong);
void JNICALL Java_com_rawlab_android_engine_NativeProcessor_nativeCancelPreview(JNIEnv*, jobject, jlong);
void JNICALL Java_com_rawlab_android_engine_NativeProcessor_nativeSetGpuMode(JNIEnv*, jobject, jlong, jint);
jobject JNICALL Java_com_rawlab_android_engine_NativeProcessor_nativeProcess(
    JNIEnv*, jobject, jlong, jstring, jstring, jobject, jint, jint, jint, jstring, jint, jint, jint, jboolean, jboolean, jobject, jlong, jintArray);
jobject JNICALL Java_com_rawlab_android_engine_NativeProcessor_nativeProcessRoi(
    JNIEnv*, jobject, jlong, jstring, jstring, jobject, jint, jint, jint, jfloat, jfloat, jfloat, jfloat, jint, jlong);
jobject JNICALL Java_com_rawlab_android_engine_NativeProcessor_nativeSampleWbProbe(
    JNIEnv*, jobject, jlong, jstring, jstring, jobject, jint, jint, jint, jint, jint, jfloat, jfloat, jint, jlong);
jobject JNICALL Java_com_rawlab_android_engine_NativeProcessor_nativeSampleHsl(
    JNIEnv*, jobject, jlong, jstring, jstring, jobject, jint, jint, jint, jint, jboolean, jlong, jlong, jfloat, jfloat, jlong);
jfloat JNICALL Java_com_rawlab_android_engine_NativeProcessor_nativeAutoExposure(
    JNIEnv*, jobject, jlong, jstring, jstring, jobject, jint, jint, jint);
jfloatArray JNICALL Java_com_rawlab_android_engine_NativeAutoAdjustBridge_nativeEstimateAutoAdjust(
    JNIEnv*, jclass, jlong, jstring, jstring, jobject, jint, jint, jint, jint, jintArray, jlong);
jobject JNICALL Java_com_rawlab_android_engine_NativeProcessor_nativeMigrateProcessing(
    JNIEnv*, jobject, jlong, jstring, jstring, jobject, jint, jint, jint, jlong);
jobject JNICALL Java_com_rawlab_android_engine_NativeProcessor_nativeCompatibilityPreview(
    JNIEnv*, jobject, jlong, jstring, jstring, jobject, jint, jint, jint, jstring);
jobject JNICALL Java_com_rawlab_android_engine_NativeProcessor_nativeInspectLens(
    JNIEnv*, jobject, jlong, jstring, jstring);
jobject JNICALL Java_com_rawlab_android_engine_NativeProcessor_nativeResolveCameraWhiteBalance(
    JNIEnv*, jobject, jlong, jstring, jint, jint, jint);
jobject JNICALL Java_com_rawlab_android_engine_NativeLookBridge_validate(JNIEnv*, jclass, jstring);
jobject JNICALL Java_com_rawlab_android_raster_NativePng16_nativeDecode(JNIEnv*, jobject, jstring, jint, jint, jint);
void JNICALL Java_com_rawlab_android_raster_NativePng16_nativeConvert(JNIEnv*, jobject, jobject, jbyteArray);
void JNICALL Java_com_rawlab_android_raster_NativePng16_nativeRelease(JNIEnv*, jobject, jobject);
jint JNICALL Java_com_rawlab_android_raster_NativeMpf_nativeInspectSdrJpegMpf(JNIEnv*, jobject, jstring);
jobject JNICALL Java_com_rawlab_android_engine_NativeHDRBridge_nativeProbe(JNIEnv*, jclass, jstring);
jintArray JNICALL Java_com_rawlab_android_engine_NativeHDRBridge_nativeGeometry(JNIEnv*, jclass, jint, jint, jstring);
jlong JNICALL Java_com_rawlab_android_engine_NativeHDRBridge_nativeDecode(JNIEnv*, jclass, jlong, jstring, jint, jlong, jobject);
jlong JNICALL Java_com_rawlab_android_engine_NativeHDRBridge_nativeRender(JNIEnv*, jclass, jlong, jlong, jstring, jint, jlong, jobject);
jobject JNICALL Java_com_rawlab_android_engine_NativeHDRBridge_nativeSampleHsl(
    JNIEnv*, jclass, jlong, jlong, jstring, jint, jlong, jlong, jfloat, jfloat, jlong);
void JNICALL Java_com_rawlab_android_engine_NativeHDRBridge_nativeExportProRAW(
    JNIEnv*, jclass, jlong, jstring, jstring, jint, jboolean, jbyteArray, jstring, jstring, jlong, jobject, jint, jint);
void JNICALL Java_com_rawlab_android_engine_NativeHDRBridge_nativeExportRasterStream(
    JNIEnv*, jclass, jlong, jstring, jstring, jint, jboolean, jbyteArray, jstring, jstring, jlong, jobject, jint, jint);
jfloatArray JNICALL Java_com_rawlab_android_engine_NativeHDRBridge_nativePlane(JNIEnv*, jclass, jlong, jboolean);
jlong JNICALL Java_com_rawlab_android_engine_NativeHDRBridge_nativeRetain(JNIEnv*, jclass, jlong);
jint JNICALL Java_com_rawlab_android_engine_NativeHDRBridge_nativeAnalyzePairLuminance(JNIEnv*, jclass, jlong, jintArray, jfloatArray);
jboolean JNICALL Java_com_rawlab_android_engine_NativeHDRBridge_nativeDisplayPairBitmap(
    JNIEnv*, jclass, jlong, jfloat, jfloat, jint, jobject, jobject);
jboolean JNICALL Java_com_rawlab_android_engine_NativeHDRBridge_nativeDisplayFloatBitmap(
    JNIEnv*, jclass, jfloatArray, jfloatArray, jint, jint, jfloat, jfloat, jint, jobject, jobject);
void JNICALL Java_com_rawlab_android_engine_NativeHDRBridge_nativeSdrBitmap(JNIEnv*, jclass, jlong, jobject);
void JNICALL Java_com_rawlab_android_engine_NativeHDRBridge_nativeRelease(JNIEnv*, jclass, jlong);
jobject JNICALL Java_com_rawlab_android_engine_NativeHDRBridge_nativeMetadata(JNIEnv*, jclass, jlong);
void JNICALL Java_com_rawlab_android_engine_NativeHDRBridge_nativeExportJpeg(
    JNIEnv*, jclass, jlong, jlong, jstring, jstring, jint, jlong, jobject, jint, jint);
jdouble JNICALL Java_com_rawlab_android_engine_ToneCurveSampling_nativeSampleParametricValue(
    JNIEnv*, jclass, jdoubleArray, jdouble);
jintArray JNICALL Java_com_rawlab_android_editor_inspection_InspectionNative_nativeInferSourceSize(
    JNIEnv*, jclass, jint, jint, jfloat, jfloat, jfloat, jfloat, jint, jboolean, jboolean, jfloat, jfloat, jfloat);
jfloatArray JNICALL Java_com_rawlab_android_editor_inspection_InspectionNative_nativeOutputNormToSourceNorm(
    JNIEnv*, jclass, jint, jint, jfloat, jfloat, jfloat, jfloat, jint, jboolean, jboolean, jfloat, jfloat, jfloat, jdouble, jdouble);
jfloatArray JNICALL Java_com_rawlab_android_editor_inspection_InspectionNative_nativeSourceNormToOutputNorm(
    JNIEnv*, jclass, jint, jint, jfloat, jfloat, jfloat, jfloat, jint, jboolean, jboolean, jfloat, jfloat, jfloat, jdouble, jdouble);
jdoubleArray JNICALL Java_com_rawlab_android_editor_inspection_InspectionNative_nativeColorFromRgb(
    JNIEnv*, jclass, jint, jint, jint);
jdoubleArray JNICALL Java_com_rawlab_android_editor_inspection_InspectionNative_nativeSampleBitmapPatch(
    JNIEnv*, jclass, jobject, jdouble, jdouble, jint);
jint JNICALL Java_com_rawlab_android_editor_inspection_InspectionNative_nativeOverlayPixel(
    JNIEnv*, jclass, jint, jint, jint, jint);
jboolean JNICALL Java_com_rawlab_android_editor_inspection_InspectionNative_nativeRenderOverlay(
    JNIEnv*, jclass, jobject, jobject, jint);
jdoubleArray JNICALL Java_com_rawlab_android_editor_inspection_InspectionNative_nativeInspectRawFocusPoint(
    JNIEnv*, jclass, jstring);
jdoubleArray JNICALL Java_com_rawlab_android_editor_inspection_InspectionNative_nativeProjectFocusPoint(
    JNIEnv*, jclass, jboolean, jint, jint, jint, jint, jint, jdouble, jdouble, jdouble, jdouble, jboolean, jint, jint,
    jfloat, jfloat, jfloat, jfloat, jint, jboolean, jboolean, jfloat, jfloat, jfloat);
jdoubleArray JNICALL Java_com_rawlab_android_editor_inspection_InspectionNative_nativeSessionProjectFocusPoint(
    JNIEnv*, jclass, jlong, jstring, jboolean, jint, jint, jint, jint, jint, jdouble, jdouble, jdouble, jdouble, jboolean, jint, jint,
    jfloat, jfloat, jfloat, jfloat, jint, jboolean, jboolean, jfloat, jfloat, jfloat);
jboolean JNICALL Java_com_rawlab_android_engine_NativeProcessor_nativeSupportsFastFullResGpu(
    JNIEnv*, jobject, jlong, jint, jint, jint, jint, jstring, jstring);
jboolean JNICALL Java_com_rawlab_android_engine_NativeProcessor_nativeSupportsHardwareBufferDisplay(
    JNIEnv*, jclass);
jint JNICALL Java_com_rawlab_android_engine_NativeProcessor_nativeRecommendedBatchConcurrency(
    JNIEnv*, jclass, jint);
jobject JNICALL Java_com_rawlab_android_engine_NativeProcessor_nativeRenderSdrHardwareBuffer(
    JNIEnv*, jobject, jlong, jstring, jstring, jobject, jint, jint, jint, jint, jint,
    jboolean, jboolean, jint, jint, jboolean, jintArray, jfloatArray, jintArray, jintArray, jlong);
jobject JNICALL Java_com_rawlab_android_engine_NativeHDRBridge_nativeRenderHdrHardwareBuffer(
    JNIEnv*, jclass, jlong, jfloat, jfloat, jint, jobject);
jint JNICALL Java_com_rawlab_android_editor_canvas_ViewportNative_nativePyramidLevel(
    JNIEnv*, jclass, jdouble, jdouble);
jdoubleArray JNICALL Java_com_rawlab_android_editor_canvas_ViewportNative_nativePyramidTiles(
    JNIEnv*, jclass, jint, jint, jint, jint, jdouble, jdouble, jdouble, jdouble, jdouble, jdouble);
jdoubleArray JNICALL Java_com_rawlab_android_editor_canvas_ViewportNative_nativePyramidLevel0Grid(
    JNIEnv*, jclass, jint, jint, jint);
jboolean JNICALL Java_com_rawlab_android_editor_canvas_ViewportNative_nativeDetailOverlayCovers(
    JNIEnv*, jclass, jint, jint, jint, jint, jint,
    jdouble, jdouble, jdouble, jdouble,
    jdouble, jdouble, jdouble, jdouble, jdouble);
jobject JNICALL Java_com_rawlab_android_engine_NativeProcessor_nativeRenderSharpenMaskPreview(
    JNIEnv*, jclass, jobject, jfloat, jfloat, jobject);
void JNICALL Java_com_rawlab_android_engine_NativeProcessor_nativeApplyParamsJson(JNIEnv*, jobject, jlong, jstring);
void JNICALL Java_com_rawlab_android_engine_NativeProcessor_nativeApplyParamsBinary(JNIEnv*, jobject, jlong, jbyteArray);
jobject JNICALL Java_com_rawlab_android_engine_NativeProcessor_nativeProcessCommitted(
    JNIEnv*, jobject, jlong, jstring, jobject, jint, jint, jint, jstring, jint, jint, jint, jboolean, jboolean, jobject, jlong, jintArray, jint, jint);
jobject JNICALL Java_com_rawlab_android_engine_NativeProcessor_nativeProcessRoiCommitted(
    JNIEnv*, jobject, jlong, jstring, jobject, jint, jint, jint, jfloat, jfloat, jfloat, jfloat, jint, jlong);
jobject JNICALL Java_com_rawlab_android_engine_NativeProcessor_nativeSampleHslCommitted(
    JNIEnv*, jobject, jlong, jstring, jobject, jint, jint, jint, jint, jboolean, jlong, jlong, jfloat, jfloat, jlong);
jintArray JNICALL Java_com_rawlab_android_engine_NativeHDRBridge_nativeGeometryCommitted(JNIEnv*, jclass, jlong, jint, jint);
jlong JNICALL Java_com_rawlab_android_engine_NativeHDRBridge_nativeDecodeCameraRawCommitted(
    JNIEnv*, jclass, jlong, jstring, jint, jlong, jobject);
jlong JNICALL Java_com_rawlab_android_engine_NativeHDRBridge_nativeRenderCommitted(
    JNIEnv*, jclass, jlong, jlong, jint, jlong, jobject);
jobject JNICALL Java_com_rawlab_android_engine_NativeHDRBridge_nativeRenderRoiCommitted(
    JNIEnv*, jclass, jlong, jlong, jint, jfloat, jfloat, jfloat, jfloat, jint, jfloat, jlong);
jobject JNICALL Java_com_rawlab_android_engine_NativeHDRBridge_nativeRenderCameraRawRoiCommitted(
    JNIEnv*, jclass, jlong, jstring, jint, jfloat, jfloat, jfloat, jfloat, jint, jfloat, jlong);
jobject JNICALL Java_com_rawlab_android_engine_NativeHDRBridge_nativeRenderFileRoiCommitted(
    JNIEnv*, jclass, jlong, jstring, jbyteArray, jint, jfloat, jfloat, jfloat, jfloat, jint, jfloat, jlong);
jobject JNICALL Java_com_rawlab_android_engine_NativeHDRBridge_nativeRoiSourceBoundsCommitted(
    JNIEnv*, jclass, jlong, jint, jint, jint, jfloat, jfloat, jfloat, jfloat, jint, jfloat);
jobject JNICALL Java_com_rawlab_android_engine_NativeHDRBridge_nativeSampleHslCommitted(
    JNIEnv*, jclass, jlong, jlong, jint, jlong, jlong, jfloat, jfloat, jlong);
}

namespace {

using Clock = std::chrono::steady_clock;

struct TestFailure : std::runtime_error {
    using std::runtime_error::runtime_error;
};

void unblockAllWaitersForCleanup();

[[noreturn]] void failTest(const std::string& message) {
    unblockAllWaitersForCleanup();
    throw TestFailure(message);
}

void require(bool condition, const std::string& message) {
    if (!condition) failTest(message);
}

enum class FakeObjKind {
    String,
    BooleanArray,
    ByteArray,
    IntArray,
    FloatArray,
    DoubleArray,
    ObjectArray,
    DirectBuffer,
    Bitmap,
    Class,
    Object,
    Throwable,
};

struct FakeJObject {
    FakeObjKind kind;
    std::string text;
    std::vector<jboolean> booleans;
    std::vector<jbyte> bytes;
    std::vector<jint> ints;
    std::vector<jfloat> floats;
    std::vector<jdouble> doubles;
    std::vector<jobject> objects;
    std::unordered_map<std::string, jvalue> fields;
    void* directAddress = nullptr;
    jlong directCapacity = 0;
    uint32_t bitmapWidth = 0;
    uint32_t bitmapHeight = 0;
    uint32_t bitmapStride = 0;
    int32_t bitmapFormat = ANDROID_BITMAP_FORMAT_RGBA_8888;
    std::vector<uint8_t> bitmapPixels;
    int bitmapLockCount = 0;
    int bitmapUnlockCount = 0;
    jint intArg = 0;
    jint secondIntArg = 0;
    std::string strArg;
    bool hasMemoryShortfall = false;
    jlong neededBytes = 0;
    jlong availableBytes = 0;
    std::string neededLabel;
    std::string availableLabel;
};

struct FakeMethodId {
    std::string className;
    std::string name;
    std::string sig;
};

struct FakeFieldId {
    std::string className;
    std::string name;
    std::string sig;
};

std::mutex gJniMutex;
std::vector<std::unique_ptr<FakeJObject>> gAllocatedObjects;
std::vector<std::unique_ptr<FakeMethodId>> gAllocatedMethods;
std::vector<std::unique_ptr<FakeFieldId>> gAllocatedFields;
std::vector<jint> gRecordedHdrProgress;
std::atomic<int> gFindClassCalls{0};
std::atomic<int> gGetFieldIdCalls{0};
std::atomic<int> gGetMethodIdCalls{0};
std::atomic<int> gGetStaticMethodIdCalls{0};
std::atomic<int> gNewByteArrayCalls{0};
std::atomic<int> gAllocateBitmapCalls{0};
std::atomic<int> gBitmapLockCalls{0};
std::atomic<int> gBitmapUnlockCalls{0};
uint32_t gMockBitmapStridePaddingBytes = 0;
uint32_t gMockProcessBufferStridePaddingBytes = 0;
uint8_t gMockProcessPixelSeed = 0;
bool gCancelOnNextBitmapLock = false;
jlong gCancelSessionIdOnBitmapLock = 0;
uint32_t gMockHdrPlaneStridePaddingFloats = 0;
bool gMockLensAppliedDistortion = false;
bool gMockLensAppliedTca = false;
bool gMockLensAppliedVignetting = false;
int gCancelRunnableCallsRemaining = 0;
int gRunnableCallCount = 0;

struct ThreadJniException {
    bool active = false;
    std::string className;
    std::string message;
    jint status = 0;
    jint unsupportedReason = 0;
    bool hasMemoryShortfall = false;
    jlong neededBytes = 0;
    jlong availableBytes = 0;
    std::string neededLabel;
    std::string availableLabel;
};
thread_local ThreadJniException gTlsException;

jobject allocObj(FakeObjKind kind) {
    auto obj = std::make_unique<FakeJObject>();
    obj->kind = kind;
    auto* raw = reinterpret_cast<jobject>(obj.get());
    std::lock_guard<std::mutex> lock(gJniMutex);
    gAllocatedObjects.push_back(std::move(obj));
    return raw;
}

jstring makeJString(const std::string& text) {
    auto* obj = reinterpret_cast<FakeJObject*>(allocObj(FakeObjKind::String));
    obj->text = text;
    return reinterpret_cast<jstring>(obj);
}

jfloatArray makeJFloatArray(const std::vector<jfloat>& values) {
    auto* obj = reinterpret_cast<FakeJObject*>(allocObj(FakeObjKind::FloatArray));
    obj->floats = values;
    return reinterpret_cast<jfloatArray>(obj);
}

jdoubleArray makeJDoubleArray(const std::vector<jdouble>& values) {
    auto* obj = reinterpret_cast<FakeJObject*>(allocObj(FakeObjKind::DoubleArray));
    obj->doubles = values;
    return reinterpret_cast<jdoubleArray>(obj);
}

jintArray makeJIntArray(const std::vector<jint>& values) {
    auto* obj = reinterpret_cast<FakeJObject*>(allocObj(FakeObjKind::IntArray));
    obj->ints = values;
    return reinterpret_cast<jintArray>(obj);
}

jbyteArray makeJByteArray(const std::vector<jbyte>& values) {
    auto* obj = reinterpret_cast<FakeJObject*>(allocObj(FakeObjKind::ByteArray));
    obj->bytes = values;
    return reinterpret_cast<jbyteArray>(obj);
}

FakeJObject* asFake(jobject obj) { return reinterpret_cast<FakeJObject*>(obj); }

jobject makeStruct(const std::string& className) {
    auto* obj = reinterpret_cast<FakeJObject*>(allocObj(FakeObjKind::Object));
    obj->text = className;
    return reinterpret_cast<jobject>(obj);
}

void setObjField(jobject obj, const std::string& name, jobject val) {
    jvalue v{}; v.l = val; asFake(obj)->fields[name] = v;
}
void setBoolField(jobject obj, const std::string& name, jboolean val) {
    jvalue v{}; v.z = val; asFake(obj)->fields[name] = v;
}
void setIntField(jobject obj, const std::string& name, jint val) {
    jvalue v{}; v.i = val; asFake(obj)->fields[name] = v;
}
void setLongField(jobject obj, const std::string& name, jlong val) {
    jvalue v{}; v.j = val; asFake(obj)->fields[name] = v;
}
void setFloatField(jobject obj, const std::string& name, jfloat val) {
    jvalue v{}; v.f = val; asFake(obj)->fields[name] = v;
}

jclass JNICALL mockFindClass(JNIEnv*, const char* name) {
    gFindClassCalls.fetch_add(1, std::memory_order_relaxed);
    auto* obj = reinterpret_cast<FakeJObject*>(allocObj(FakeObjKind::Class));
    obj->text = name ? name : "";
    return reinterpret_cast<jclass>(obj);
}

jobject JNICALL mockNewGlobalRef(JNIEnv*, jobject obj) {
    return obj;
}

void JNICALL mockDeleteGlobalRef(JNIEnv*, jobject) {}

jmethodID JNICALL mockGetMethodID(JNIEnv*, jclass clazz, const char* name, const char* sig) {
    gGetMethodIdCalls.fetch_add(1, std::memory_order_relaxed);
    auto method = std::make_unique<FakeMethodId>();
    method->className = clazz ? asFake(clazz)->text : "";
    method->name = name ? name : "";
    method->sig = sig ? sig : "";
    auto* raw = reinterpret_cast<jmethodID>(method.get());
    std::lock_guard<std::mutex> lock(gJniMutex);
    gAllocatedMethods.push_back(std::move(method));
    return raw;
}

jmethodID JNICALL mockGetStaticMethodID(JNIEnv*, jclass clazz, const char* name, const char* sig) {
    gGetStaticMethodIdCalls.fetch_add(1, std::memory_order_relaxed);
    auto method = std::make_unique<FakeMethodId>();
    method->className = clazz ? asFake(clazz)->text : "";
    method->name = name ? name : "";
    method->sig = sig ? sig : "";
    auto* raw = reinterpret_cast<jmethodID>(method.get());
    std::lock_guard<std::mutex> lock(gJniMutex);
    gAllocatedMethods.push_back(std::move(method));
    return raw;
}

jobject makeFakeBitmap(uint32_t width, uint32_t height, uint32_t extraStrideBytes = 0) {
    auto* obj = reinterpret_cast<FakeJObject*>(allocObj(FakeObjKind::Bitmap));
    obj->bitmapWidth = width;
    obj->bitmapHeight = height;
    obj->bitmapStride = width * 4u + extraStrideBytes;
    obj->bitmapFormat = ANDROID_BITMAP_FORMAT_RGBA_8888;
    obj->bitmapPixels.assign(static_cast<size_t>(obj->bitmapStride) * height, 0xAA);
    return reinterpret_cast<jobject>(obj);
}

jobject makeFakeF16Bitmap(uint32_t width, uint32_t height, uint32_t extraStrideBytes = 0) {
    auto* obj = reinterpret_cast<FakeJObject*>(allocObj(FakeObjKind::Bitmap));
    obj->bitmapWidth = width;
    obj->bitmapHeight = height;
    obj->bitmapStride = width * 8u + extraStrideBytes;
    obj->bitmapFormat = ANDROID_BITMAP_FORMAT_RGBA_F16;
    obj->bitmapPixels.assign(static_cast<size_t>(obj->bitmapStride) * height, 0xAA);
    return reinterpret_cast<jobject>(obj);
}

jobject JNICALL mockCallStaticObjectMethodV(JNIEnv*, jclass, jmethodID method, va_list args) {
    auto* mid = reinterpret_cast<FakeMethodId*>(method);
    if (mid && mid->className == "com/rawlab/android/engine/NativeFrame" && mid->name == "allocateBitmap") {
        gAllocateBitmapCalls.fetch_add(1, std::memory_order_relaxed);
        const jint w = va_arg(args, jint);
        const jint h = va_arg(args, jint);
        jobject reusable = va_arg(args, jobject);
        if (reusable && asFake(reusable)->kind == FakeObjKind::Bitmap &&
            asFake(reusable)->bitmapWidth == static_cast<uint32_t>(w) &&
            asFake(reusable)->bitmapHeight == static_cast<uint32_t>(h)) {
            return reusable;
        }
        return makeFakeBitmap(static_cast<uint32_t>(w), static_cast<uint32_t>(h), gMockBitmapStridePaddingBytes);
    }
    return nullptr;
}

void JNICALL mockCallVoidMethodV(JNIEnv* env, jobject, jmethodID method, va_list args) {
    auto* mid = reinterpret_cast<FakeMethodId*>(method);
    if (mid && mid->className == "com/rawlab/android/engine/HDRProgressListener" && mid->name == "onProgress") {
        const jint permille = va_arg(args, jint);
        std::lock_guard<std::mutex> lock(gJniMutex);
        gRecordedHdrProgress.push_back(permille);
    } else if (mid && mid->className == "java/lang/Runnable" && mid->name == "run") {
        gRunnableCallCount++;
        if (gCancelRunnableCallsRemaining > 0 && --gCancelRunnableCallsRemaining == 0) {
            gTlsException.active = true;
            gTlsException.className = "java/lang/IllegalStateException";
            gTlsException.message = "cancelled";
        }
        (void)env;
    }
}

jfieldID JNICALL mockGetFieldID(JNIEnv*, jclass clazz, const char* name, const char* sig) {
    gGetFieldIdCalls.fetch_add(1, std::memory_order_relaxed);
    auto field = std::make_unique<FakeFieldId>();
    field->className = clazz ? asFake(clazz)->text : "";
    field->name = name ? name : "";
    field->sig = sig ? sig : "";
    auto* raw = reinterpret_cast<jfieldID>(field.get());
    std::lock_guard<std::mutex> lock(gJniMutex);
    gAllocatedFields.push_back(std::move(field));
    return raw;
}

jobject JNICALL mockGetObjectField(JNIEnv*, jobject obj, jfieldID fid) {
    if (!obj || !fid) return nullptr;
    const auto& name = reinterpret_cast<FakeFieldId*>(fid)->name;
    auto it = asFake(obj)->fields.find(name);
    return it == asFake(obj)->fields.end() ? nullptr : it->second.l;
}

jboolean JNICALL mockGetBooleanField(JNIEnv*, jobject obj, jfieldID fid) {
    if (!obj || !fid) return JNI_FALSE;
    const auto& name = reinterpret_cast<FakeFieldId*>(fid)->name;
    auto it = asFake(obj)->fields.find(name);
    return it == asFake(obj)->fields.end() ? JNI_FALSE : it->second.z;
}

jint JNICALL mockGetIntField(JNIEnv*, jobject obj, jfieldID fid) {
    if (!obj || !fid) return 0;
    const auto& name = reinterpret_cast<FakeFieldId*>(fid)->name;
    auto it = asFake(obj)->fields.find(name);
    return it == asFake(obj)->fields.end() ? 0 : it->second.i;
}

jlong JNICALL mockGetLongField(JNIEnv*, jobject obj, jfieldID fid) {
    if (!obj || !fid) return 0;
    const auto& name = reinterpret_cast<FakeFieldId*>(fid)->name;
    auto it = asFake(obj)->fields.find(name);
    return it == asFake(obj)->fields.end() ? 0 : it->second.j;
}

jfloat JNICALL mockGetFloatField(JNIEnv*, jobject obj, jfieldID fid) {
    if (!obj || !fid) return 0.f;
    const auto& name = reinterpret_cast<FakeFieldId*>(fid)->name;
    auto it = asFake(obj)->fields.find(name);
    return it == asFake(obj)->fields.end() ? 0.f : it->second.f;
}

jdouble JNICALL mockGetDoubleField(JNIEnv*, jobject obj, jfieldID fid) {
    if (!obj || !fid) return 0.0;
    const auto& name = reinterpret_cast<FakeFieldId*>(fid)->name;
    auto it = asFake(obj)->fields.find(name);
    return it == asFake(obj)->fields.end() ? 0.0 : it->second.d;
}

jobject JNICALL mockNewObjectV(JNIEnv*, jclass clazz, jmethodID method, va_list args) {
    auto* obj = reinterpret_cast<FakeJObject*>(allocObj(FakeObjKind::Object));
    obj->text = clazz ? asFake(clazz)->text : "";
    auto* mid = reinterpret_cast<FakeMethodId*>(method);
    const std::string cls = mid ? mid->className : obj->text;
    if (cls == "java/lang/String") {
        obj->kind = FakeObjKind::String;
        auto bytes = va_arg(args, jbyteArray);
        (void)va_arg(args, jstring);
        if (bytes) {
            const auto& raw = asFake(bytes)->bytes;
            obj->text.assign(reinterpret_cast<const char*>(raw.data()), raw.size());
        } else {
            obj->text.clear();
        }
    } else if (cls == "com/rawlab/android/engine/NativeProcessingException") {
        obj->kind = FakeObjKind::Throwable;
        obj->intArg = va_arg(args, jint);
        auto msg = va_arg(args, jstring);
        obj->strArg = msg ? asFake(msg)->text : "";
        obj->secondIntArg = va_arg(args, jint);
    } else if (cls == "com/rawlab/android/engine/HDRProcessingException") {
        obj->kind = FakeObjKind::Throwable;
        obj->intArg = va_arg(args, jint);
        obj->secondIntArg = va_arg(args, jint);
        obj->fields["field"].i = va_arg(args, jint);
        obj->hasMemoryShortfall = va_arg(args, int) != 0;
        obj->neededBytes = va_arg(args, jlong);
        obj->availableBytes = va_arg(args, jlong);
        auto neededStr = va_arg(args, jstring);
        auto availableStr = va_arg(args, jstring);
        obj->neededLabel = neededStr ? asFake(neededStr)->text : "";
        obj->availableLabel = availableStr ? asFake(availableStr)->text : "";
    } else if (cls == "com/rawlab/android/engine/LUTColorContractException") {
        obj->kind = FakeObjKind::Throwable;
        obj->intArg = va_arg(args, jint);
        obj->fields["reason"].i = obj->intArg;
    } else if (cls == "com/rawlab/android/engine/NativeFrame") {
        obj->fields["width"].i = va_arg(args, jint);
        obj->fields["height"].i = va_arg(args, jint);
        obj->fields["bitmap"].l = va_arg(args, jobject);
        obj->fields["rawTemperature"].f = static_cast<jfloat>(va_arg(args, double));
        obj->fields["rawTint"].f = static_cast<jfloat>(va_arg(args, double));
        obj->fields["backend"].i = va_arg(args, jint);
        obj->fields["histogram"].l = va_arg(args, jobject);
    } else if (cls == "com/rawlab/android/engine/NativeRoiBounds") {
        obj->fields["x0"].i = va_arg(args, jint);
        obj->fields["y0"].i = va_arg(args, jint);
        obj->fields["x1"].i = va_arg(args, jint);
        obj->fields["y1"].i = va_arg(args, jint);
        obj->fields["fullWidth"].i = va_arg(args, jint);
        obj->fields["fullHeight"].i = va_arg(args, jint);
    } else if (cls == "com/rawlab/android/engine/NativeRoiFrame") {
        obj->fields["frame"].l = va_arg(args, jobject);
        obj->fields["bounds"].l = va_arg(args, jobject);
    } else if (cls == "com/rawlab/android/engine/NativeWbProbeResult") {
        obj->fields["availability"].i = va_arg(args, jint);
        obj->fields["temperature"].f = static_cast<jfloat>(va_arg(args, double));
        obj->fields["tint"].f = static_cast<jfloat>(va_arg(args, double));
        obj->fields["validPixelCount"].i = va_arg(args, jint);
        obj->fields["rejectedOverexposedCount"].i = va_arg(args, jint);
    } else if (cls == "com/rawlab/android/engine/NativeHslProbeResult") {
        obj->fields["availability"].i = va_arg(args, jint);
        obj->fields["previewQuality"].z = static_cast<jboolean>(va_arg(args, int));
        obj->fields["rgb"].l = va_arg(args, jobject);
        obj->fields["weights"].l = va_arg(args, jobject);
    } else if (cls == "com/rawlab/android/engine/NativeLensInspection") {
        obj->fields["appliedDistortion"].z = static_cast<jboolean>(va_arg(args, int));
        obj->fields["appliedTca"].z = static_cast<jboolean>(va_arg(args, int));
        obj->fields["appliedVignetting"].z = static_cast<jboolean>(va_arg(args, int));
    } else if (cls == "com/rawlab/android/engine/NativeLookValidation") {
        obj->fields["format"].i = va_arg(args, jint);
        obj->fields["version"].i = va_arg(args, jint);
        obj->fields["colorState"].i = va_arg(args, jint);
    } else if (cls == "com/rawlab/android/engine/NativeCameraWhiteBalance") {
        obj->fields["temperature"].f = static_cast<jfloat>(va_arg(args, double));
        obj->fields["tint"].f = static_cast<jfloat>(va_arg(args, double));
    } else if (cls == "com/rawlab/android/engine/NativeMigrationResult") {
        obj->fields["sourceVersion"].i = va_arg(args, jint);
        obj->fields["targetVersion"].i = va_arg(args, jint);
        obj->fields["disposition"].i = va_arg(args, jint);
        obj->fields["evaluationCount"].i = va_arg(args, jint);
        obj->fields["exposureEv"].f = static_cast<jfloat>(va_arg(args, double));
        obj->fields["contrast"].f = static_cast<jfloat>(va_arg(args, double));
    }
    return reinterpret_cast<jobject>(obj);
}

jint JNICALL mockThrow(JNIEnv*, jthrowable throwable) {
    auto* obj = asFake(throwable);
    gTlsException.active = true;
    gTlsException.className = obj ? obj->text : "java/lang/Throwable";
    gTlsException.message = obj ? obj->strArg : "";
    gTlsException.status = obj ? obj->intArg : 0;
    gTlsException.unsupportedReason = obj ? obj->secondIntArg : 0;
    gTlsException.hasMemoryShortfall = obj ? obj->hasMemoryShortfall : false;
    gTlsException.neededBytes = obj ? obj->neededBytes : 0;
    gTlsException.availableBytes = obj ? obj->availableBytes : 0;
    gTlsException.neededLabel = obj ? obj->neededLabel : "";
    gTlsException.availableLabel = obj ? obj->availableLabel : "";
    return 0;
}

jint JNICALL mockThrowNew(JNIEnv*, jclass clazz, const char* msg) {
    gTlsException.active = true;
    gTlsException.className = clazz ? asFake(clazz)->text : "java/lang/Exception";
    gTlsException.message = msg ? msg : "";
    gTlsException.status = 0;
    return 0;
}

jboolean JNICALL mockExceptionCheck(JNIEnv*) { return gTlsException.active ? JNI_TRUE : JNI_FALSE; }
jthrowable JNICALL mockExceptionOccurred(JNIEnv*) {
    if (!gTlsException.active) return nullptr;
    auto* obj = reinterpret_cast<FakeJObject*>(allocObj(FakeObjKind::Throwable));
    obj->text = gTlsException.className.empty() ? "java/lang/Throwable" : gTlsException.className;
    obj->strArg = gTlsException.message;
    obj->intArg = gTlsException.status;
    obj->secondIntArg = gTlsException.unsupportedReason;
    return reinterpret_cast<jthrowable>(obj);
}
void JNICALL mockExceptionClear(JNIEnv*) { gTlsException = {}; }
void JNICALL mockDeleteLocalRef(JNIEnv*, jobject) {}

jstring JNICALL mockNewStringUTF(JNIEnv*, const char* utf) {
    return makeJString(utf ? utf : "");
}

const char* JNICALL mockGetStringUTFChars(JNIEnv*, jstring str, jboolean* isCopy) {
    if (isCopy) *isCopy = JNI_FALSE;
    return str ? asFake(str)->text.c_str() : nullptr;
}

void JNICALL mockReleaseStringUTFChars(JNIEnv*, jstring, const char*) {}

jsize JNICALL mockGetArrayLength(JNIEnv*, jarray array) {
    if (!array) return 0;
    const auto* obj = asFake(array);
    switch (obj->kind) {
        case FakeObjKind::BooleanArray: return static_cast<jsize>(obj->booleans.size());
        case FakeObjKind::ByteArray: return static_cast<jsize>(obj->bytes.size());
        case FakeObjKind::IntArray: return static_cast<jsize>(obj->ints.size());
        case FakeObjKind::FloatArray: return static_cast<jsize>(obj->floats.size());
        case FakeObjKind::DoubleArray: return static_cast<jsize>(obj->doubles.size());
        case FakeObjKind::ObjectArray: return static_cast<jsize>(obj->objects.size());
        default: return 0;
    }
}

jbooleanArray JNICALL mockNewBooleanArray(JNIEnv*, jsize len) {
    auto* obj = reinterpret_cast<FakeJObject*>(allocObj(FakeObjKind::BooleanArray));
    obj->booleans.resize(static_cast<size_t>(len));
    return reinterpret_cast<jbooleanArray>(obj);
}

jbyteArray JNICALL mockNewByteArray(JNIEnv*, jsize len) {
    gNewByteArrayCalls.fetch_add(1, std::memory_order_relaxed);
    auto* obj = reinterpret_cast<FakeJObject*>(allocObj(FakeObjKind::ByteArray));
    obj->bytes.resize(static_cast<size_t>(len));
    return reinterpret_cast<jbyteArray>(obj);
}

jintArray JNICALL mockNewIntArray(JNIEnv*, jsize len) {
    auto* obj = reinterpret_cast<FakeJObject*>(allocObj(FakeObjKind::IntArray));
    obj->ints.resize(static_cast<size_t>(len));
    return reinterpret_cast<jintArray>(obj);
}

jfloatArray JNICALL mockNewFloatArray(JNIEnv*, jsize len) {
    auto* obj = reinterpret_cast<FakeJObject*>(allocObj(FakeObjKind::FloatArray));
    obj->floats.resize(static_cast<size_t>(len));
    return reinterpret_cast<jfloatArray>(obj);
}

jdoubleArray JNICALL mockNewDoubleArray(JNIEnv*, jsize len) {
    auto* obj = reinterpret_cast<FakeJObject*>(allocObj(FakeObjKind::DoubleArray));
    obj->doubles.resize(static_cast<size_t>(len));
    return reinterpret_cast<jdoubleArray>(obj);
}

jboolean JNICALL mockIsSameObject(JNIEnv*, jobject a, jobject b) {
    return a == b ? JNI_TRUE : JNI_FALSE;
}

void JNICALL mockGetByteArrayRegion(JNIEnv*, jbyteArray arr, jsize start, jsize len, jbyte* buf) {
    if (!arr || !buf) return;
    std::memcpy(buf, asFake(arr)->bytes.data() + start, static_cast<size_t>(len) * sizeof(jbyte));
}

void JNICALL mockSetByteArrayRegion(JNIEnv*, jbyteArray arr, jsize start, jsize len, const jbyte* buf) {
    if (!arr || !buf) return;
    std::memcpy(asFake(arr)->bytes.data() + start, buf, static_cast<size_t>(len) * sizeof(jbyte));
}

void JNICALL mockSetBooleanArrayRegion(JNIEnv*, jbooleanArray arr, jsize start, jsize len, const jboolean* buf) {
    if (!arr || !buf) return;
    std::memcpy(asFake(arr)->booleans.data() + start, buf, static_cast<size_t>(len) * sizeof(jboolean));
}

void JNICALL mockGetIntArrayRegion(JNIEnv*, jintArray arr, jsize start, jsize len, jint* buf) {
    if (!arr || !buf) return;
    std::memcpy(buf, asFake(arr)->ints.data() + start, static_cast<size_t>(len) * sizeof(jint));
}

void JNICALL mockSetIntArrayRegion(JNIEnv*, jintArray arr, jsize start, jsize len, const jint* buf) {
    if (!arr || !buf) return;
    std::memcpy(asFake(arr)->ints.data() + start, buf, static_cast<size_t>(len) * sizeof(jint));
}

void JNICALL mockGetFloatArrayRegion(JNIEnv*, jfloatArray arr, jsize start, jsize len, jfloat* buf) {
    if (!arr || !buf) return;
    std::memcpy(buf, asFake(arr)->floats.data() + start, static_cast<size_t>(len) * sizeof(jfloat));
}

void JNICALL mockSetFloatArrayRegion(JNIEnv*, jfloatArray arr, jsize start, jsize len, const jfloat* buf) {
    if (!arr || !buf) return;
    std::memcpy(asFake(arr)->floats.data() + start, buf, static_cast<size_t>(len) * sizeof(jfloat));
}

void JNICALL mockGetDoubleArrayRegion(JNIEnv*, jdoubleArray arr, jsize start, jsize len, jdouble* buf) {
    if (!arr || !buf) return;
    std::memcpy(buf, asFake(arr)->doubles.data() + start, static_cast<size_t>(len) * sizeof(jdouble));
}

void JNICALL mockSetDoubleArrayRegion(JNIEnv*, jdoubleArray arr, jsize start, jsize len, const jdouble* buf) {
    if (!arr || !buf) return;
    std::memcpy(asFake(arr)->doubles.data() + start, buf, static_cast<size_t>(len) * sizeof(jdouble));
}

jobject JNICALL mockGetObjectArrayElement(JNIEnv*, jobjectArray arr, jsize index) {
    return arr ? asFake(arr)->objects[static_cast<size_t>(index)] : nullptr;
}

jobjectArray JNICALL mockNewObjectArray(JNIEnv*, jsize len, jclass, jobject init) {
    auto* obj = reinterpret_cast<FakeJObject*>(allocObj(FakeObjKind::ObjectArray));
    obj->objects.assign(static_cast<size_t>(len), init);
    return reinterpret_cast<jobjectArray>(obj);
}

void JNICALL mockSetObjectArrayElement(JNIEnv*, jobjectArray arr, jsize index, jobject val) {
    if (arr) asFake(arr)->objects[static_cast<size_t>(index)] = val;
}

jbyte* JNICALL mockGetByteArrayElements(JNIEnv*, jbyteArray arr, jboolean* isCopy) {
    if (isCopy) *isCopy = JNI_FALSE;
    return arr ? asFake(arr)->bytes.data() : nullptr;
}

void JNICALL mockReleaseByteArrayElements(JNIEnv*, jbyteArray, jbyte*, jint) {}

void* JNICALL mockGetPrimitiveArrayCritical(JNIEnv*, jarray arr, jboolean* isCopy) {
    if (isCopy) *isCopy = JNI_FALSE;
    if (!arr) return nullptr;
    auto* obj = asFake(arr);
    switch (obj->kind) {
        case FakeObjKind::FloatArray: return obj->floats.data();
        case FakeObjKind::IntArray: return obj->ints.data();
        case FakeObjKind::ByteArray: return obj->bytes.data();
        case FakeObjKind::DoubleArray: return obj->doubles.data();
        case FakeObjKind::BooleanArray: return obj->booleans.data();
        default: return nullptr;
    }
}

void JNICALL mockReleasePrimitiveArrayCritical(JNIEnv*, jarray, void*, jint) {}

jobject JNICALL mockNewDirectByteBuffer(JNIEnv*, void* address, jlong capacity) {
    auto* obj = reinterpret_cast<FakeJObject*>(allocObj(FakeObjKind::DirectBuffer));
    obj->directAddress = address;
    obj->directCapacity = capacity;
    return reinterpret_cast<jobject>(obj);
}

void* JNICALL mockGetDirectBufferAddress(JNIEnv*, jobject buf) {
    return buf && asFake(buf)->kind == FakeObjKind::DirectBuffer ? asFake(buf)->directAddress : nullptr;
}

jlong JNICALL mockGetDirectBufferCapacity(JNIEnv*, jobject buf) {
    return buf && asFake(buf)->kind == FakeObjKind::DirectBuffer ? asFake(buf)->directCapacity : -1;
}

JNINativeInterface_ makeEnvTable() {
    JNINativeInterface_ t{};
    t.FindClass = mockFindClass;
    t.NewGlobalRef = mockNewGlobalRef;
    t.DeleteGlobalRef = mockDeleteGlobalRef;
    t.NewObjectV = mockNewObjectV;
    t.Throw = mockThrow;
    t.ThrowNew = mockThrowNew;
    t.ExceptionCheck = mockExceptionCheck;
    t.ExceptionOccurred = mockExceptionOccurred;
    t.ExceptionClear = mockExceptionClear;
    t.DeleteLocalRef = mockDeleteLocalRef;
    t.GetMethodID = mockGetMethodID;
    t.GetStaticMethodID = mockGetStaticMethodID;
    t.CallVoidMethodV = mockCallVoidMethodV;
    t.CallStaticObjectMethodV = mockCallStaticObjectMethodV;
    t.GetFieldID = mockGetFieldID;
    t.GetObjectField = mockGetObjectField;
    t.GetBooleanField = mockGetBooleanField;
    t.GetIntField = mockGetIntField;
    t.GetLongField = mockGetLongField;
    t.GetFloatField = mockGetFloatField;
    t.GetDoubleField = mockGetDoubleField;
    t.NewStringUTF = mockNewStringUTF;
    t.GetStringUTFChars = mockGetStringUTFChars;
    t.ReleaseStringUTFChars = mockReleaseStringUTFChars;
    t.GetArrayLength = mockGetArrayLength;
    t.NewBooleanArray = mockNewBooleanArray;
    t.NewByteArray = mockNewByteArray;
    t.NewIntArray = mockNewIntArray;
    t.NewFloatArray = mockNewFloatArray;
    t.NewDoubleArray = mockNewDoubleArray;
    t.IsSameObject = mockIsSameObject;
    t.GetByteArrayElements = mockGetByteArrayElements;
    t.ReleaseByteArrayElements = mockReleaseByteArrayElements;
    t.GetByteArrayRegion = mockGetByteArrayRegion;
    t.SetBooleanArrayRegion = mockSetBooleanArrayRegion;
    t.SetByteArrayRegion = mockSetByteArrayRegion;
    t.GetIntArrayRegion = mockGetIntArrayRegion;
    t.SetIntArrayRegion = mockSetIntArrayRegion;
    t.GetFloatArrayRegion = mockGetFloatArrayRegion;
    t.SetFloatArrayRegion = mockSetFloatArrayRegion;
    t.GetDoubleArrayRegion = mockGetDoubleArrayRegion;
    t.SetDoubleArrayRegion = mockSetDoubleArrayRegion;
    t.NewObjectArray = mockNewObjectArray;
    t.GetObjectArrayElement = mockGetObjectArrayElement;
    t.SetObjectArrayElement = mockSetObjectArrayElement;
    t.NewDirectByteBuffer = mockNewDirectByteBuffer;
    t.GetDirectBufferAddress = mockGetDirectBufferAddress;
    t.GetDirectBufferCapacity = mockGetDirectBufferCapacity;
    t.GetPrimitiveArrayCritical = mockGetPrimitiveArrayCritical;
    t.ReleasePrimitiveArrayCritical = mockReleasePrimitiveArrayCritical;
    return t;
}

JNINativeInterface_ gEnvTable = makeEnvTable();

struct LocalEnv {
    JNIEnv env;
    LocalEnv() {
        env.functions = &gEnvTable;
        gTlsException = {};
    }
    JNIEnv* ptr() { return &env; }
};

ThreadJniException consumeException() {
    auto copy = gTlsException;
    gTlsException = {};
    return copy;
}

int hostBitmapGetInfo(JNIEnv*, jobject bitmap, AndroidBitmapInfo* info) {
    if (!bitmap || !info) return ANDROID_BITMAP_RESULT_BAD_PARAMETER;
    auto* obj = asFake(bitmap);
    if (obj->kind != FakeObjKind::Bitmap) return ANDROID_BITMAP_RESULT_BAD_PARAMETER;
    info->width = obj->bitmapWidth;
    info->height = obj->bitmapHeight;
    info->stride = obj->bitmapStride;
    info->format = obj->bitmapFormat;
    info->flags = 0;
    return ANDROID_BITMAP_RESULT_SUCCESS;
}

int hostBitmapLockPixels(JNIEnv*, jobject bitmap, void** addrPtr) {
    if (!bitmap || !addrPtr) return ANDROID_BITMAP_RESULT_BAD_PARAMETER;
    auto* obj = asFake(bitmap);
    if (obj->kind != FakeObjKind::Bitmap) return ANDROID_BITMAP_RESULT_BAD_PARAMETER;
    gBitmapLockCalls.fetch_add(1, std::memory_order_relaxed);
    obj->bitmapLockCount++;
    *addrPtr = obj->bitmapPixels.data();
    if (gCancelOnNextBitmapLock && gCancelSessionIdOnBitmapLock > 0) {
        gCancelOnNextBitmapLock = false;
        LocalEnv cancelEnv;
        Java_com_rawlab_android_engine_NativeProcessor_nativeCancelPreview(
            cancelEnv.ptr(), nullptr, gCancelSessionIdOnBitmapLock);
    }
    return ANDROID_BITMAP_RESULT_SUCCESS;
}

int hostBitmapUnlockPixels(JNIEnv*, jobject bitmap) {
    if (!bitmap) return ANDROID_BITMAP_RESULT_BAD_PARAMETER;
    auto* obj = asFake(bitmap);
    if (obj->kind != FakeObjKind::Bitmap) return ANDROID_BITMAP_RESULT_BAD_PARAMETER;
    gBitmapUnlockCalls.fetch_add(1, std::memory_order_relaxed);
    obj->bitmapUnlockCount++;
    return ANDROID_BITMAP_RESULT_SUCCESS;
}

RawLabHostBitmapHooks gHostBitmapHooks{
    hostBitmapGetInfo,
    hostBitmapLockPixels,
    hostBitmapUnlockPixels,
};

struct MockSessionState {
    uint64_t id = 0;
    sony2fuji_cancel_callback cancelCb = nullptr;
    void* cancelCtx = nullptr;
    sony2fuji_hdr_progress_callback progressCb = nullptr;
    void* progressCtx = nullptr;
    int activeCalls = 0;
    int maxConcurrentCalls = 0;
    int totalProcessCalls = 0;
    bool viewportRoiEnabled = false;
    bool destroyed = false;
};

struct MockHdrPairState {
    uint64_t token = 0;
    std::vector<float> hdrPixels;
    std::vector<float> sdrPixels;
    bool released = false;
};

std::mutex gCoreMutex;
std::condition_variable gCoreCv;
uint64_t gNextMockSessionId = 1;
uint64_t gNextMockToken = 1;
std::unordered_map<sony2fuji_session*, std::unique_ptr<MockSessionState>> gMockSessions;
std::unordered_map<uint64_t, std::shared_ptr<MockHdrPairState>> gMockPairs;

int gSessionDestroyCount = 0;
int gHdrPairReleaseCount = 0;
std::vector<std::string> gEventLog;

int gTargetConcurrentProcesses = 0;
int gActiveProcesses = 0;
int gMaxConcurrentProcesses = 0;
bool gProcessBarrierTimedOut = false;
std::set<sony2fuji_session*> gEnteredProcessSessions;

sony2fuji_session* gHoldProcessForSession = nullptr;
bool gReleaseHeldProcess = false;

int gStallAnalyzeOnWidth = 0;
bool gAnalyzeEntered = false;
bool gReleaseAnalyze = false;

int gTargetConcurrentHdrRenders = 0;
int gActiveHdrRenders = 0;
int gMaxConcurrentHdrRenders = 0;
bool gHdrRenderTimedOut = false;

uint64_t gHoldHdrExportToken = 0;
bool gHdrExportEntered = false;
bool gReleaseHdrExport = false;

bool gCapturePayloads = false;
sony2fuji_render_options_v1 gCapturedRenderOptions{};
std::string gCapturedEditStateJson;
std::string gCapturedInputPath;
std::string gCapturedOutputPath;
std::string gCapturedParamsJson;
sony2fuji_hdr_render_options_v1 gCapturedHdrRenderOptions{};
std::string gCapturedHdrEditStateJson;
std::string gCapturedHdrGeometryJson;
std::string gCapturedCompatConfigJson;
sony2fuji_recipe_wb_request gCapturedRecipeWbRequest{};
std::string gCapturedRecipeWbInputPath;
std::string gCapturedMpfPath;
int32_t gMockMpfResult = 0;
sony2fuji_status gMockResolveRecipeWbStatus = SONY2FUJI_STATUS_OK;
sony2fuji_status gMockEffectiveWbStatus = SONY2FUJI_STATUS_OK;
sony2fuji_status gMockProcessStatus = SONY2FUJI_STATUS_OK;
sony2fuji_status gMockHdrProbeStatus = SONY2FUJI_STATUS_OK;
uint32_t gMockHdrProbeReason = 0;
uint32_t gMockHdrProbeField = 0;
bool gMockMemoryShortfallValid = false;
uint64_t gMockMemoryShortfallNeeded = 0;
uint64_t gMockMemoryShortfallAvailable = 0;
sony2fuji_status gMockFormatMemoryPairStatus = SONY2FUJI_STATUS_OK;
int gFormatMemoryPairCalls = 0;
sony2fuji_status gMockValidateLookStatus = SONY2FUJI_STATUS_OK;
sony2fuji_lut_color_state gMockLutColorState = SONY2FUJI_LUT_LEGACY_DECLARATION;
sony2fuji_unsupported_reason gMockUnsupportedReason = SONY2FUJI_UNSUPPORTED_NONE;
float gMockEffectiveWbTemp = 5500.0f;
float gMockEffectiveWbTint = 0.0f;
bool gLastProcessSawViewportRoi = false;
bool gInjectNonFiniteSdr = false;
sony2fuji_fast_gpu_query_v1 gCapturedFastGpuQuery{};
std::string gCapturedFastGpuInputPath;
std::string gCapturedFastGpuEditJson;
bool gCapturedFastGpuEditJsonPresent = false;
int32_t gMockFastGpuSupported = 1;
sony2fuji_status gMockFastGpuStatus = SONY2FUJI_STATUS_OK;
sony2fuji_status gMockInspectFocusStatus = SONY2FUJI_STATUS_OK;
sony2fuji_focus_point_info gMockFocusPointInfo{};
std::string gCapturedFocusInspectPath;
std::string gCapturedFocusProjectPath;
sony2fuji_session* gCapturedFocusProjectSession = nullptr;

void unblockAllWaitersForCleanup() {
    std::lock_guard<std::mutex> lock(gCoreMutex);
    gTargetConcurrentProcesses = 0;
    gReleaseHeldProcess = true;
    gReleaseAnalyze = true;
    gTargetConcurrentHdrRenders = 0;
    gReleaseHdrExport = true;
    gCoreCv.notify_all();
}

struct ThreadJoiner {
    std::thread& t;
    ~ThreadJoiner() {
        if (t.joinable()) {
            unblockAllWaitersForCleanup();
            t.join();
        }
    }
};

void clearJniRegistries() {
    {
        std::lock_guard<std::mutex> lock(rawlab::jni::cancellationMutex);
        rawlab::jni::cancellationStates.clear();
    }
    {
        std::lock_guard<std::mutex> lock(rawlab::jni::sessionsMutex);
        rawlab::jni::sessions.clear();
    }
    {
        std::lock_guard<std::mutex> lock(rawlab::jni::hdrPairsMutex);
        rawlab::jni::hdrPairs.clear();
    }
}

void resetMocks() {
    *rawlabHostBitmapHooksSlot() = &gHostBitmapHooks;
    clearJniRegistries();
    gNewByteArrayCalls.store(0, std::memory_order_relaxed);
    gAllocateBitmapCalls.store(0, std::memory_order_relaxed);
    gBitmapLockCalls.store(0, std::memory_order_relaxed);
    gBitmapUnlockCalls.store(0, std::memory_order_relaxed);
    gMockBitmapStridePaddingBytes = 0;
    gMockProcessBufferStridePaddingBytes = 0;
    gMockProcessPixelSeed = 0;
    gCancelOnNextBitmapLock = false;
    gCancelSessionIdOnBitmapLock = 0;
    gMockHdrPlaneStridePaddingFloats = 0;
    gMockLensAppliedDistortion = false;
    gMockLensAppliedTca = false;
    gMockLensAppliedVignetting = false;
    gCancelRunnableCallsRemaining = 0;
    gRunnableCallCount = 0;
    std::lock_guard<std::mutex> lock(gCoreMutex);
    gMockSessions.clear();
    gMockPairs.clear();
    gSessionDestroyCount = 0;
    gHdrPairReleaseCount = 0;
    gEventLog.clear();
    gRecordedHdrProgress.clear();
    gTargetConcurrentProcesses = 0;
    gActiveProcesses = 0;
    gMaxConcurrentProcesses = 0;
    gProcessBarrierTimedOut = false;
    gEnteredProcessSessions.clear();
    gHoldProcessForSession = nullptr;
    gReleaseHeldProcess = false;
    gStallAnalyzeOnWidth = 0;
    gAnalyzeEntered = false;
    gReleaseAnalyze = false;
    gTargetConcurrentHdrRenders = 0;
    gActiveHdrRenders = 0;
    gMaxConcurrentHdrRenders = 0;
    gHdrRenderTimedOut = false;
    gHoldHdrExportToken = 0;
    gHdrExportEntered = false;
    gReleaseHdrExport = false;
    gCapturePayloads = false;
    gCapturedRenderOptions = {};
    gCapturedEditStateJson.clear();
    gCapturedInputPath.clear();
    gCapturedOutputPath.clear();
    gCapturedParamsJson.clear();
    gCapturedHdrRenderOptions = {};
    gCapturedHdrEditStateJson.clear();
    gCapturedHdrGeometryJson.clear();
    gCapturedCompatConfigJson.clear();
    gCapturedRecipeWbRequest = {};
    gCapturedRecipeWbInputPath.clear();
    gCapturedMpfPath.clear();
    gMockMpfResult = 0;
    gMockResolveRecipeWbStatus = SONY2FUJI_STATUS_OK;
    gMockEffectiveWbStatus = SONY2FUJI_STATUS_OK;
    gMockProcessStatus = SONY2FUJI_STATUS_OK;
    gMockHdrProbeStatus = SONY2FUJI_STATUS_OK;
    gMockHdrProbeReason = 0;
    gMockHdrProbeField = 0;
    gMockMemoryShortfallValid = false;
    gMockMemoryShortfallNeeded = 0;
    gMockMemoryShortfallAvailable = 0;
    gMockFormatMemoryPairStatus = SONY2FUJI_STATUS_OK;
    gFormatMemoryPairCalls = 0;
    gMockValidateLookStatus = SONY2FUJI_STATUS_OK;
    gMockLutColorState = SONY2FUJI_LUT_LEGACY_DECLARATION;
    gMockUnsupportedReason = SONY2FUJI_UNSUPPORTED_NONE;
    gMockEffectiveWbTemp = 5500.0f;
    gMockEffectiveWbTint = 0.0f;
    gLastProcessSawViewportRoi = false;
    gInjectNonFiniteSdr = false;
    gCapturedFastGpuQuery = {};
    gCapturedFastGpuInputPath.clear();
    gCapturedFastGpuEditJson.clear();
    gCapturedFastGpuEditJsonPresent = false;
    gMockFastGpuSupported = 1;
    gMockFastGpuStatus = SONY2FUJI_STATUS_OK;
    gMockInspectFocusStatus = SONY2FUJI_STATUS_OK;
    gMockFocusPointInfo = {};
    gCapturedFocusInspectPath.clear();
    gCapturedFocusProjectPath.clear();
    gCapturedFocusProjectSession = nullptr;
}

class SessionCallScope {
    sony2fuji_session* s_;
public:
    explicit SessionCallScope(sony2fuji_session* s) : s_(s) {
        bool valid = false;
        {
            std::lock_guard<std::mutex> lock(gCoreMutex);
            auto it = gMockSessions.find(s_);
            if (it != gMockSessions.end() && !it->second->destroyed) {
                valid = true;
                auto& st = *it->second;
                st.activeCalls++;
                if (st.activeCalls > st.maxConcurrentCalls) st.maxConcurrentCalls = st.activeCalls;
            }
        }
        require(valid, "Use-after-destroy or unknown sony2fuji_session*");
    }
    ~SessionCallScope() {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        auto it = gMockSessions.find(s_);
        if (it != gMockSessions.end()) {
            it->second->activeCalls--;
        }
    }
};

struct SessionCallbacks {
    sony2fuji_hdr_progress_callback progressCb = nullptr;
    void* progressCtx = nullptr;
    sony2fuji_cancel_callback cancelCb = nullptr;
    void* cancelCtx = nullptr;
};

SessionCallbacks snapshotSessionCallbacks(sony2fuji_session* s) {
    SessionCallbacks out{};
    if (!s) return out;
    std::lock_guard<std::mutex> lock(gCoreMutex);
    auto it = gMockSessions.find(s);
    if (it != gMockSessions.end()) {
        out.progressCb = it->second->progressCb;
        out.progressCtx = it->second->progressCtx;
        out.cancelCb = it->second->cancelCb;
        out.cancelCtx = it->second->cancelCtx;
    }
    return out;
}

template <class Fn>
sony2fuji_status runHdrWithSessionCallbacks(sony2fuji_session* s, Fn&& fn) {
    std::optional<SessionCallScope> scope;
    if (s) scope.emplace(s);
    const auto callbacks = snapshotSessionCallbacks(s);
    if (callbacks.cancelCb && callbacks.cancelCb(callbacks.cancelCtx)) {
        return SONY2FUJI_STATUS_CANCELLED;
    }
    if (callbacks.progressCb) {
        callbacks.progressCb(callbacks.progressCtx, 0, 1000);
    }
    const sony2fuji_status status = fn();
    if (status == SONY2FUJI_STATUS_OK && callbacks.progressCb) {
        callbacks.progressCb(callbacks.progressCtx, 1000, 1000);
    }
    return status;
}

}

struct sony2fuji_session {
    uint64_t magic = 0x53455353;
};

struct sony2fuji_hsl_probe {
    int dummy = 0;
};

extern "C" {

sony2fuji_status sony2fuji_session_create(sony2fuji_session** out_session) {
    auto* ptr = new sony2fuji_session{};
    std::lock_guard<std::mutex> lock(gCoreMutex);
    auto st = std::make_unique<MockSessionState>();
    st->id = gNextMockSessionId++;
    gMockSessions.emplace(ptr, std::move(st));
    *out_session = ptr;
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_status sony2fuji_session_destroy(sony2fuji_session* session) {
    if (!session) return SONY2FUJI_STATUS_OK;
    bool known = false;
    bool idle = false;
    {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        auto it = gMockSessions.find(session);
        if (it != gMockSessions.end()) {
            known = true;
            idle = (it->second->activeCalls == 0);
            if (idle) {
                it->second->destroyed = true;
                gMockSessions.erase(it);
                gSessionDestroyCount++;
                gEventLog.push_back("session_destroy");
            }
        }
    }
    require(known, "sony2fuji_session_destroy called on unknown session");
    require(idle, "sony2fuji_session_destroy called while call in flight");
    gCoreCv.notify_all();
    delete session;
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_status sony2fuji_session_set_gpu_config(sony2fuji_session* s, const sony2fuji_gpu_config*) {
    SessionCallScope scope(s);
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_set_lens_database(sony2fuji_session* s, const char*) {
    SessionCallScope scope(s);
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_set_display_lens_metadata(sony2fuji_session* s, const sony2fuji_lens_metadata*) {
    SessionCallScope scope(s);
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_set_lens_correction_v2(sony2fuji_session* s, const sony2fuji_lens_correction_config_v2*) {
    SessionCallScope scope(s);
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_set_tone_curves(sony2fuji_session* s, const sony2fuji_tone_curve_set_config*) {
    SessionCallScope scope(s);
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_set_tone_curve(sony2fuji_session* s, const sony2fuji_tone_curve_config*) {
    SessionCallScope scope(s);
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_set_color_grading(sony2fuji_session* s, const sony2fuji_color_grading_config*) {
    SessionCallScope scope(s);
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_set_tone_controls(sony2fuji_session* s, const sony2fuji_tone_controls_config*) {
    SessionCallScope scope(s);
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_set_atmosphere(sony2fuji_session* s, const sony2fuji_atmosphere_config*) {
    SessionCallScope scope(s);
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_set_geometry(sony2fuji_session* s, const sony2fuji_geometry_config*) {
    SessionCallScope scope(s);
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_set_perspective(sony2fuji_session* s, const sony2fuji_perspective_config*) {
    SessionCallScope scope(s);
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_get_geometry_size(const sony2fuji_session* s, uint32_t* w, uint32_t* h) {
    SessionCallScope scope(const_cast<sony2fuji_session*>(s));
    *w = 64; *h = 64;
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_get_raw_source_info(
    const sony2fuji_session* s, sony2fuji_raw_source_info_v1* out_info
) {
    if (!out_info ||
        out_info->version != SONY2FUJI_RAW_SOURCE_INFO_VERSION ||
        out_info->struct_size != sizeof(*out_info)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    SessionCallScope scope(const_cast<sony2fuji_session*>(s));
    out_info->cfa_kind = SONY2FUJI_RAW_CFA_BAYER;
    out_info->capabilities = SONY2FUJI_RAW_CAP_NOISE_REDUCTION |
                             SONY2FUJI_RAW_CAP_CAPTURE_SHARPENING |
                             SONY2FUJI_RAW_CAP_DUAL_DEMOSAIC;
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_get_capture_sharpening_report(
    const sony2fuji_session* s, sony2fuji_capture_sharpening_report_v1* out_report
) {
    if (!out_report ||
        out_report->version != SONY2FUJI_CAPTURE_SHARPENING_REPORT_VERSION ||
        out_report->struct_size != sizeof(*out_report)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    SessionCallScope scope(const_cast<sony2fuji_session*>(s));
    std::memset(out_report, 0, sizeof(*out_report));
    out_report->version = SONY2FUJI_CAPTURE_SHARPENING_REPORT_VERSION;
    out_report->struct_size = sizeof(*out_report);
    out_report->requested = 1;
    out_report->eligible = 1;
    out_report->applied = 1;
    out_report->auto_source = SONY2FUJI_CAPTURE_SHARPENING_AUTO_FALLBACK;
    out_report->iterations = 5;
    out_report->applied_sigma = 0.80f;
    out_report->estimated_auto_sigma = 0.80f;
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_render_capture_sharpening_mask_preview(
    sony2fuji_session* s,
    const char* input_path,
    float norm_x0,
    float norm_y0,
    float norm_x1,
    float norm_y1,
    uint32_t max_output_long_edge,
    sony2fuji_buffer* out_rgba8
) {
    if (out_rgba8) *out_rgba8 = {};
    if (!s || !input_path || !*input_path || !out_rgba8 ||
        norm_x0 < 0.0f || norm_y0 < 0.0f || norm_x1 > 1.0f || norm_y1 > 1.0f ||
        norm_x0 >= norm_x1 || norm_y0 >= norm_y1) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    SessionCallScope scope(s);
    const uint32_t dim = max_output_long_edge > 0 ? std::min<uint32_t>(max_output_long_edge, 4u) : 4u;
    const size_t bytes = static_cast<size_t>(dim) * static_cast<size_t>(dim) * 4u;
    void* buf = std::malloc(bytes);
    if (!buf) return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    std::memset(buf, 0x80, bytes);
    out_rgba8->data = buf;
    out_rgba8->size_bytes = bytes;
    out_rgba8->width = dim;
    out_rgba8->height = dim;
    out_rgba8->stride_bytes = dim * 4u;
    out_rgba8->pixel_format = SONY2FUJI_PIXEL_RGBA8;
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_inspect_lens_v2(sony2fuji_session* s, const char*, sony2fuji_lens_report_v2* r,
    sony2fuji_lens_profile_v2*, uint32_t, uint32_t* count) {
    SessionCallScope scope(s);
    if (r) {
        std::memset(r, 0, sizeof(*r));
        r->base.applied_distortion = gMockLensAppliedDistortion ? 1 : 0;
        r->base.applied_tca = gMockLensAppliedTca ? 1 : 0;
        r->applied_vignetting = gMockLensAppliedVignetting ? 1 : 0;
    }
    *count = 0;
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_inspect_lens_metadata_v2(sony2fuji_session* s, const sony2fuji_lens_metadata*,
    sony2fuji_lens_report_v2* r, sony2fuji_lens_profile_v2*, uint32_t, uint32_t* count) {
    SessionCallScope scope(s);
    if (r) {
        std::memset(r, 0, sizeof(*r));
        r->base.applied_distortion = gMockLensAppliedDistortion ? 1 : 0;
        r->base.applied_tca = gMockLensAppliedTca ? 1 : 0;
        r->applied_vignetting = gMockLensAppliedVignetting ? 1 : 0;
    }
    *count = 0;
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_get_lens_report_v2(sony2fuji_session* s, sony2fuji_lens_report_v2* r) {
    SessionCallScope scope(s);
    std::memset(r, 0, sizeof(*r));
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_apply_params(sony2fuji_session* s, const char* recipe_json) {
    SessionCallScope scope(s);
    if (!recipe_json || !*recipe_json) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    if (gCapturePayloads) {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        gCapturedParamsJson = recipe_json;
    }
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_migrate_processing_json(
    sony2fuji_session* s, const sony2fuji_render_options_v1*, const char* edit_state_json,
    sony2fuji_processing_migration_result* r) {
    SessionCallScope scope(s);
    if (!edit_state_json || !*edit_state_json || !r) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    std::memset(r, 0, sizeof(*r));
    r->source_version = 2;
    r->target_version = 3;
    r->disposition = 1;
    r->evaluation_count = 20;
    r->exposure_ev = 0.75f;
    r->contrast = 1.1f;
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_create_hsl_probe_json(
    sony2fuji_session* s, const sony2fuji_render_options_v1*, const char* edit_state_json,
    uint64_t, uint64_t, sony2fuji_hsl_probe** out) {
    SessionCallScope scope(s);
    if (!edit_state_json || !*edit_state_json || !out) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    *out = new sony2fuji_hsl_probe{};
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_set_cancellation_callback(sony2fuji_session* s, sony2fuji_cancel_callback cb, void* ctx) {
    SessionCallScope scope(s);
    std::lock_guard<std::mutex> lock(gCoreMutex);
    auto it = gMockSessions.find(s);
    if (it != gMockSessions.end()) {
        it->second->cancelCb = cb;
        it->second->cancelCtx = ctx;
    }
    gCoreCv.notify_all();
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_supports_fast_full_res_gpu(
    sony2fuji_session* s,
    const sony2fuji_fast_gpu_query_v1* query,
    const char* edit_state_json,
    int32_t* out_supported) {
    SessionCallScope scope(s);
    if (out_supported) *out_supported = 0;
    if (!query || !out_supported || query->version != SONY2FUJI_FAST_GPU_QUERY_V1_VERSION ||
        query->struct_size < sizeof(sony2fuji_fast_gpu_query_v1)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    if (edit_state_json && !*edit_state_json) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    std::lock_guard<std::mutex> lock(gCoreMutex);
    gCapturedFastGpuQuery = *query;
    gCapturedFastGpuInputPath = query->input_path ? query->input_path : "";
    gCapturedFastGpuEditJsonPresent = (edit_state_json != nullptr);
    gCapturedFastGpuEditJson = edit_state_json ? edit_state_json : "";
    if (gMockFastGpuStatus == SONY2FUJI_STATUS_OK) {
        *out_supported = gMockFastGpuSupported;
    }
    return gMockFastGpuStatus;
}
sony2fuji_status sony2fuji_session_set_hdr_progress_callback(sony2fuji_session* s,
    sony2fuji_hdr_progress_callback cb, void* ctx) {
    SessionCallScope scope(s);
    std::lock_guard<std::mutex> lock(gCoreMutex);
    auto it = gMockSessions.find(s);
    if (it != gMockSessions.end()) {
        it->second->progressCb = cb;
        it->second->progressCtx = ctx;
    }
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_render(
    sony2fuji_session* s, const sony2fuji_render_options_v1* options, const char* edit_state_json,
    sony2fuji_buffer* out, sony2fuji_viewport_roi_result* out_roi) {
    SessionCallScope scope(s);
    sony2fuji_cancel_callback cancelCb = nullptr;
    void* cancelCtx = nullptr;
    {
        std::unique_lock<std::mutex> lock(gCoreMutex);
        if (gCapturePayloads && options) {
            gCapturedRenderOptions = *options;
            gCapturedInputPath = options->input_path ? options->input_path : "";
            gCapturedOutputPath = options->output_path ? options->output_path : "";
            gCapturedEditStateJson = edit_state_json ? edit_state_json : "";
        }
        gMockSessions.at(s)->totalProcessCalls++;
        gLastProcessSawViewportRoi = (options && options->viewport_roi != nullptr && options->viewport_roi->enabled != 0);
        gActiveProcesses++;
        if (gActiveProcesses > gMaxConcurrentProcesses) gMaxConcurrentProcesses = gActiveProcesses;
        gEnteredProcessSessions.insert(s);
        cancelCb = gMockSessions.at(s)->cancelCb;
        cancelCtx = gMockSessions.at(s)->cancelCtx;
        gCoreCv.notify_all();

        if (gTargetConcurrentProcesses > 0) {
            if (!gCoreCv.wait_for(lock, std::chrono::milliseconds(1500),
                    [] { return static_cast<int>(gEnteredProcessSessions.size()) >= gTargetConcurrentProcesses; })) {
                gProcessBarrierTimedOut = true;
            }
        }
        if (gHoldProcessForSession == s) {
            gCoreCv.wait_for(lock, std::chrono::milliseconds(2000), [] { return gReleaseHeldProcess; });
            auto it = gMockSessions.find(s);
            if (it != gMockSessions.end()) {
                cancelCb = it->second->cancelCb;
                cancelCtx = it->second->cancelCtx;
            }
        }
        gActiveProcesses--;
        gEventLog.push_back("process_exit");
        gCoreCv.notify_all();
    }

    if (cancelCb && cancelCb(cancelCtx) != 0) {
        return SONY2FUJI_STATUS_CANCELLED;
    }
    if (gMockProcessStatus != SONY2FUJI_STATUS_OK) {
        return gMockProcessStatus;
    }
    if (out_roi) {
        out_roi->active = 1;
        out_roi->native_x0 = 0; out_roi->native_y0 = 0;
        out_roi->native_x1 = 2; out_roi->native_y1 = 2;
        out_roi->full_native_width = 2; out_roi->full_native_height = 2;
    }
    if (!out) return SONY2FUJI_STATUS_OK;

    const uint32_t dim = (options && options->preview_long_edge > 0) ? options->preview_long_edge : 16u;
    const uint32_t strideBytes = dim * 4u + gMockProcessBufferStridePaddingBytes;
    const size_t size = static_cast<size_t>(strideBytes) * dim;
    auto* bytes = static_cast<uint8_t*>(std::calloc(1, size));
    if (gMockProcessPixelSeed != 0 && bytes) {
        for (uint32_t y = 0; y < dim; ++y) {
            uint8_t* row = bytes + static_cast<size_t>(y) * strideBytes;
            for (uint32_t x = 0; x < dim; ++x) {
                row[x * 4 + 0] = static_cast<uint8_t>((gMockProcessPixelSeed + x + y * 3) & 0xFF);
                row[x * 4 + 1] = static_cast<uint8_t>((gMockProcessPixelSeed + x * 2 + y) & 0xFF);
                row[x * 4 + 2] = static_cast<uint8_t>((gMockProcessPixelSeed + x + y * 5) & 0xFF);
                row[x * 4 + 3] = 255;
            }
        }
    }
    out->data = bytes;
    out->size_bytes = size;
    out->width = dim;
    out->height = dim;
    out->stride_bytes = strideBytes;
    out->pixel_format = SONY2FUJI_PIXEL_RGBA8;
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_preview_lut_compatibility_json(
    sony2fuji_session* s, const sony2fuji_render_options_v1* options,
    const char* edit_state_json, const char* configuration_json, sony2fuji_buffer* out) {
    if (gCapturePayloads) {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        gCapturedCompatConfigJson = configuration_json ? configuration_json : "";
    }
    return sony2fuji_session_render(s, options, edit_state_json, out, nullptr);
}
sony2fuji_status sony2fuji_session_estimate_auto_exposure_json(
    sony2fuji_session* s, const sony2fuji_render_options_v1*, const char*, float* ev) {
    SessionCallScope scope(s);
    *ev = 0.25f;
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status gMockAutoAdjustStatus = SONY2FUJI_STATUS_OK;
std::string gMockAutoAdjustX3fError;
sony2fuji_auto_adjust_scene gCapturedAutoAdjustScene = SONY2FUJI_AUTO_ADJUST_SCENE_AUTO;
sony2fuji_render_options_v1 gCapturedAutoAdjustOptions{};
std::string gCapturedAutoAdjustJson;
std::string gCapturedAutoAdjustPath;
bool gAutoAdjustSawCancelCallback = false;

sony2fuji_status sony2fuji_session_estimate_auto_adjust_json(
    sony2fuji_session* s, const sony2fuji_render_options_v1* options, const char* edit_state_json,
    sony2fuji_auto_adjust_scene scene, sony2fuji_auto_adjust_result_v1* out_result) {
    SessionCallScope scope(s);
    if (!options || !edit_state_json || !*edit_state_json || !out_result ||
        out_result->version != SONY2FUJI_AUTO_ADJUST_RESULT_VERSION ||
        out_result->struct_size < sizeof(*out_result)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    sony2fuji_cancel_callback cancelCb = nullptr;
    void* cancelCtx = nullptr;
    {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        gCapturedAutoAdjustOptions = *options;
        gCapturedAutoAdjustJson = edit_state_json;
        gCapturedAutoAdjustPath = options->input_path ? options->input_path : "";
        gCapturedAutoAdjustScene = scene;
        auto it = gMockSessions.find(s);
        if (it != gMockSessions.end()) {
            cancelCb = it->second->cancelCb;
            cancelCtx = it->second->cancelCtx;
        }
        gAutoAdjustSawCancelCallback = (cancelCb != nullptr);
    }
    if (cancelCb && cancelCb(cancelCtx)) return SONY2FUJI_STATUS_CANCELLED;
    if (gMockAutoAdjustStatus != SONY2FUJI_STATUS_OK) return gMockAutoAdjustStatus;
    out_result->exposure_ev = 0.65f;
    out_result->white_balance = SONY2FUJI_AUTO_ADJUST_WB_TEMPERATURE;
    out_result->temperature = 5750.0f;
    out_result->tint = 9.0f;
    out_result->as_shot_temperature = 5200.0f;
    out_result->as_shot_tint = 3.0f;
    out_result->contrast = 0.12f;
    out_result->highlights = -0.35f;
    out_result->shadows = 0.25f;
    out_result->black_point = -0.08f;
    out_result->white_point = 0.11f;
    out_result->vibrance = 0.18f;
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_get_raw_white_balance(const sony2fuji_session* s, float* t, float* tint) {
    SessionCallScope scope(const_cast<sony2fuji_session*>(s));
    *t = 5500.f; *tint = 0.f;
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_get_effective_raw_white_balance(const sony2fuji_session* s, float* t, float* tint) {
    SessionCallScope scope(const_cast<sony2fuji_session*>(s));
    if (gMockEffectiveWbStatus != SONY2FUJI_STATUS_OK) return gMockEffectiveWbStatus;
    *t = gMockEffectiveWbTemp;
    *tint = gMockEffectiveWbTint;
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_resolve_recipe_wb(sony2fuji_session* s, const sony2fuji_recipe_wb_request* req,
    sony2fuji_recipe_wb_result* res) {
    SessionCallScope scope(s);
    if (res) {
        *res = {};
        res->version = SONY2FUJI_RECIPE_WB_RESULT_VERSION;
        res->struct_size = sizeof(*res);
    }
    if (!req || !res) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    if (gCapturePayloads) {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        gCapturedRecipeWbRequest = *req;
        gCapturedRecipeWbInputPath = req->input_path ? req->input_path : "";
    }
    if (gMockResolveRecipeWbStatus != SONY2FUJI_STATUS_OK) return gMockResolveRecipeWbStatus;
    res->wb_mode = (req->recipe_active && (req->custom_wb || req->tint * req->recipe_strength != 0.0f))
        ? SONY2FUJI_WB_TEMPERATURE
        : (req->custom_wb ? SONY2FUJI_WB_TEMPERATURE : SONY2FUJI_WB_CAMERA);
    res->camera_temperature = 5200.0f;
    res->camera_tint = 4.0f;
    res->camera_calibrated = 1;
    res->temperature = req->custom_wb ? req->temperature : res->camera_temperature;
    res->tint = req->recipe_active ? (res->camera_tint + req->tint * req->recipe_strength) : req->tint;
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_sample_wb_probe_json(
    sony2fuji_session* s, const sony2fuji_render_options_v1* options, const char* edit_state_json,
    const sony2fuji_wb_probe_query* query, sony2fuji_wb_probe_result* out) {
    SessionCallScope scope(s);
    if (!options || !edit_state_json || !*edit_state_json || !query || !out) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    gCapturedRenderOptions = *options;
    out->availability = SONY2FUJI_WB_PROBE_AVAILABLE;
    out->valid_pixel_count = query->window_size * query->window_size;
    out->rejected_overexposed_count = 0;
    out->temperature = 5420.0f;
    out->tint = -12.5f;
    return SONY2FUJI_STATUS_OK;
}
int32_t sony2fuji_inspect_sdr_jpeg_mpf(const char* path) {
    gCapturedMpfPath = path ? path : "";
    return gMockMpfResult;
}
int32_t sony2fuji_is_normal_x3f(const char*, sony2fuji_x3f_mode) { return 0; }
sony2fuji_render_backend sony2fuji_session_get_last_backend(const sony2fuji_session*) {
    return SONY2FUJI_BACKEND_CPU;
}
sony2fuji_unsupported_reason sony2fuji_session_get_unsupported_reason(const sony2fuji_session*) {
    return gMockUnsupportedReason;
}
const char* sony2fuji_session_x3f_error(const sony2fuji_session*) {
    return gMockAutoAdjustX3fError.empty() ? nullptr : gMockAutoAdjustX3fError.c_str();
}
void sony2fuji_release_buffer(sony2fuji_buffer* b) {
    if (b && b->data) {
        std::free(b->data);
        b->data = nullptr;
        b->size_bytes = 0;
    }
}
void sony2fuji_release_blob(sony2fuji_blob* b) {
    if (b) { b->data = nullptr; b->size_bytes = 0; }
}
const char* sony2fuji_status_message(sony2fuji_status status) {
    switch (status) {
        case SONY2FUJI_STATUS_CANCELLED: return "Cancelled";
        case SONY2FUJI_STATUS_OUT_OF_MEMORY: return "Out of memory";
        default: return "Mock status";
    }
}
sony2fuji_status sony2fuji_sample_tone_curve(const sony2fuji_tone_curve_config*, const double* x, double* y, uint32_t n) {
    std::memcpy(y, x, n * sizeof(double));
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_sample_tone_curve_v2(const sony2fuji_tone_curve_config*,
    const sony2fuji_tone_curve_parametric_config*, const double* x, double* y, uint32_t n) {
    std::memcpy(y, x, n * sizeof(double));
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_validate_look(const char*, sony2fuji_look_format* f, uint32_t* v) {
    if (f) *f = SONY2FUJI_LOOK_CUBE;
    if (v) *v = 1;
    return gMockValidateLookStatus;
}
sony2fuji_lut_color_state sony2fuji_inspect_lut_color(const char*) { return gMockLutColorState; }
sony2fuji_status sony2fuji_inspect_lut_compatibility(const char*, sony2fuji_blob*) { return SONY2FUJI_STATUS_OK; }
sony2fuji_status sony2fuji_prepare_lut_compatibility(const char*, const char*, sony2fuji_blob*) { return SONY2FUJI_STATUS_OK; }
sony2fuji_status sony2fuji_compile_dcp_with_options(const void*, size_t, const char*, const void*, size_t, uint32_t,
    sony2fuji_blob*, sony2fuji_dcp_error*) { return SONY2FUJI_STATUS_OK; }
sony2fuji_status sony2fuji_compare_lut_previews(const sony2fuji_buffer*, const sony2fuji_buffer*, const char*,
    sony2fuji_blob*) { return SONY2FUJI_STATUS_OK; }
int32_t sony2fuji_x3f_available(void) { return 1; }
int32_t sony2fuji_wavelet_denoise_available(void) { return 1; }
sony2fuji_status sony2fuji_x3f_default_mode(const char*, sony2fuji_x3f_mode* m) {
    *m = SONY2FUJI_X3F_NORMAL;
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_extract_capture_metadata_json(const char*, sony2fuji_blob* out_json_blob) {
    sony2fuji_release_blob(out_json_blob);
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_analyze_image(const sony2fuji_buffer* buffer, sony2fuji_gpu_mode, uint32_t* counts,
    uint32_t* shadows, uint32_t* highlights, sony2fuji_buffer*) {
    if (buffer && gStallAnalyzeOnWidth > 0 && static_cast<int>(buffer->width) == gStallAnalyzeOnWidth) {
        std::unique_lock<std::mutex> lock(gCoreMutex);
        gAnalyzeEntered = true;
        gCoreCv.notify_all();
        gCoreCv.wait_for(lock, std::chrono::milliseconds(2000), [] { return gReleaseAnalyze; });
    }
    if (counts) std::memset(counts, 0, sizeof(uint32_t) * 768);
    if (shadows) *shadows = 0;
    if (highlights) *highlights = 0;
    return SONY2FUJI_STATUS_OK;
}
void sony2fuji_hsl_probe_destroy(sony2fuji_hsl_probe* p) { delete p; }
sony2fuji_status sony2fuji_hsl_probe_sample(const sony2fuji_hsl_probe*, const sony2fuji_hsl_probe_query*,
    sony2fuji_hsl_probe_result* out) {
    std::memset(out, 0, sizeof(*out));
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_inspect_raw_focus_point(const char* input_path, sony2fuji_focus_point_info* out_info) {
    if (!out_info || out_info->version != SONY2FUJI_FOCUS_POINT_INFO_VERSION ||
        out_info->struct_size != sizeof(*out_info) || out_info->reserved0 != 0 ||
        !input_path || !*input_path) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        gCapturedFocusInspectPath = input_path;
    }
    if (gMockInspectFocusStatus != SONY2FUJI_STATUS_OK) return gMockInspectFocusStatus;
    *out_info = gMockFocusPointInfo;
    out_info->version = SONY2FUJI_FOCUS_POINT_INFO_VERSION;
    out_info->struct_size = sizeof(*out_info);
    out_info->reserved0 = 0;
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_project_focus_point(
    const sony2fuji_focus_point_info* info,
    const sony2fuji_geometry_config* geometry,
    const sony2fuji_perspective_config*,
    sony2fuji_focus_point_projection* out_projection) {
    if (!info || !out_projection ||
        info->version != SONY2FUJI_FOCUS_POINT_INFO_VERSION ||
        info->struct_size != sizeof(*info) ||
        out_projection->version != SONY2FUJI_FOCUS_POINT_PROJECTION_VERSION ||
        out_projection->struct_size != sizeof(*out_projection) ||
        out_projection->reserved0 != 0 || out_projection->reserved1 != 0) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    std::memset(out_projection, 0, sizeof(*out_projection));
    out_projection->version = SONY2FUJI_FOCUS_POINT_PROJECTION_VERSION;
    out_projection->struct_size = sizeof(*out_projection);
    out_projection->output_width = info->oriented_source_width;
    out_projection->output_height = info->oriented_source_height;
    if (!info->available) {
        out_projection->visible = 0;
        return SONY2FUJI_STATUS_OK;
    }
    const double cx = geometry ? geometry->crop_x : 0.0;
    const double cy = geometry ? geometry->crop_y : 0.0;
    const double cw = geometry ? geometry->crop_width : 1.0;
    const double ch = geometry ? geometry->crop_height : 1.0;
    const bool inside = cw > 0.0 && ch > 0.0 &&
        info->norm_x >= cx && info->norm_x <= cx + cw &&
        info->norm_y >= cy && info->norm_y <= cy + ch;
    out_projection->visible = inside ? 1 : 0;
    if (inside) {
        out_projection->norm_x = (info->norm_x - cx) / cw;
        out_projection->norm_y = (info->norm_y - cy) / ch;
        out_projection->has_box = info->has_box;
        out_projection->norm_width = info->has_box ? (info->norm_width / cw) : 0.0;
        out_projection->norm_height = info->has_box ? (info->norm_height / ch) : 0.0;
    }
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_project_focus_point(
    sony2fuji_session* session,
    const char* input_path,
    const sony2fuji_focus_point_info* info,
    const sony2fuji_geometry_config* geometry,
    const sony2fuji_perspective_config* perspective,
    sony2fuji_focus_point_projection* out_projection) {
    std::optional<SessionCallScope> scope;
    if (session != nullptr) scope.emplace(session);
    {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        gCapturedFocusProjectSession = session;
        gCapturedFocusProjectPath = input_path ? input_path : "";
    }
    return sony2fuji_project_focus_point(info, geometry, perspective, out_projection);
}

sony2fuji_status sony2fuji_hdr_probe(const char*, sony2fuji_hdr_source_info_v1*, sony2fuji_hdr_diagnostic_v1* diagnostic) {
    if (gMockHdrProbeStatus != SONY2FUJI_STATUS_OK) {
        if (diagnostic) {
            diagnostic->reason = gMockHdrProbeReason;
            diagnostic->field = gMockHdrProbeField;
        }
        return gMockHdrProbeStatus;
    }
    return SONY2FUJI_STATUS_OK;
}
int32_t sony2fuji_hdr_get_last_memory_shortfall(uint64_t* out_needed_bytes, uint64_t* out_available_bytes) {
    if (!gMockMemoryShortfallValid) {
        if (out_needed_bytes) *out_needed_bytes = 0;
        if (out_available_bytes) *out_available_bytes = 0;
        return 0;
    }
    if (out_needed_bytes) *out_needed_bytes = gMockMemoryShortfallNeeded;
    if (out_available_bytes) *out_available_bytes = gMockMemoryShortfallAvailable;
    return 1;
}
sony2fuji_status sony2fuji_hdr_format_memory_pair(
    uint64_t needed_bytes, uint64_t available_bytes,
    char* out_needed, uint32_t needed_capacity,
    char* out_available, uint32_t available_capacity) {
    gFormatMemoryPairCalls++;
    if (gMockFormatMemoryPairStatus != SONY2FUJI_STATUS_OK) return gMockFormatMemoryPairStatus;
    if (!out_needed || !out_available || needed_capacity == 0 || available_capacity == 0) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    constexpr uint64_t kMiB = 1024ull * 1024ull;
    const std::string needed = std::to_string(needed_bytes / kMiB) + " MiB";
    const std::string available = std::to_string(available_bytes / kMiB) + " MiB";
    if (needed.size() + 1 > needed_capacity || available.size() + 1 > available_capacity) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    std::memcpy(out_needed, needed.c_str(), needed.size() + 1);
    std::memcpy(out_available, available.c_str(), available.size() + 1);
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_hdr_probe_camera_raw_with_processing(const char*, sony2fuji_processing_version,
    sony2fuji_hdr_source_info_v1*, sony2fuji_hdr_diagnostic_v1*) { return SONY2FUJI_STATUS_OK; }
sony2fuji_status sony2fuji_hdr_probe_proraw(const char*, sony2fuji_hdr_source_info_v1*, sony2fuji_hdr_diagnostic_v1*) {
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_hdr_probe_look(const char*, sony2fuji_hdr_look_info_v1*, sony2fuji_hdr_diagnostic_v1*) {
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_hdr_probe_camera_profile(const char*, sony2fuji_hdr_camera_profile_info_v1*,
    sony2fuji_hdr_diagnostic_v1*) { return SONY2FUJI_STATUS_OK; }
sony2fuji_status sony2fuji_hdr_geometry_size_json(uint32_t w, uint32_t h, const sony2fuji_hdr_render_options_v1*,
    const char* edit_state_json, uint32_t* ow, uint32_t* oh, sony2fuji_hdr_diagnostic_v1*) {
    if (!edit_state_json || !*edit_state_json) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    if (gCapturePayloads) {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        gCapturedHdrGeometryJson = edit_state_json;
    }
    *ow = w; *oh = h;
    return SONY2FUJI_STATUS_OK;
}

static sony2fuji_hdr_image_pair_v1 makeMockPair() {
    std::lock_guard<std::mutex> lock(gCoreMutex);
    auto pair = std::make_shared<MockHdrPairState>();
    pair->token = gNextMockToken++;
    const uint32_t hdrWidth = 2;
    const uint32_t hdrHeight = 2;
    const uint32_t hdrStrideFloats = hdrWidth * 3 + gMockHdrPlaneStridePaddingFloats;
    pair->hdrPixels.assign(static_cast<size_t>(hdrStrideFloats) * hdrHeight, 0.0f);
    pair->sdrPixels.assign(static_cast<size_t>(hdrStrideFloats) * hdrHeight, 0.0f);
    for (uint32_t y = 0; y < hdrHeight; ++y) {
        for (uint32_t x = 0; x < hdrWidth; ++x) {
            const size_t idx = static_cast<size_t>(y) * hdrStrideFloats + x * 3;
            pair->hdrPixels[idx + 0] = 1.0f + y * 0.25f + x * 0.1f;
            pair->hdrPixels[idx + 1] = 1.0f;
            pair->hdrPixels[idx + 2] = 0.5f;
            pair->sdrPixels[idx + 0] = 0.5f;
            pair->sdrPixels[idx + 1] = 0.25f;
            pair->sdrPixels[idx + 2] = 0.75f;
        }
    }
    if (gInjectNonFiniteSdr) {
        pair->sdrPixels[0] = std::numeric_limits<float>::quiet_NaN();
    }
    gMockPairs.emplace(pair->token, pair);

    sony2fuji_hdr_image_pair_v1 out{};
    out.version = SONY2FUJI_HDR_VERSION;
    out.struct_size = sizeof(out);
    out.hdr = {SONY2FUJI_HDR_VERSION, sizeof(out.hdr), pair->hdrPixels.data(), pair->hdrPixels.size() * sizeof(float),
        hdrWidth, hdrHeight, static_cast<uint32_t>(hdrStrideFloats * sizeof(float)), SONY2FUJI_HDR_RGB32F_LINEAR, SONY2FUJI_HDR_LINEAR_SRGB, 2.0f, SONY2FUJI_HDR_HEADROOM_MEASURED};
    out.sdr = {SONY2FUJI_HDR_VERSION, sizeof(out.sdr), pair->sdrPixels.data(), pair->sdrPixels.size() * sizeof(float),
        hdrWidth, hdrHeight, static_cast<uint32_t>(hdrStrideFloats * sizeof(float)), SONY2FUJI_HDR_RGB32F_LINEAR, SONY2FUJI_HDR_LINEAR_SRGB, 1.0f, SONY2FUJI_HDR_HEADROOM_MEASURED};
    out.native_width = 2; out.native_height = 2;
    out.output_native_width = 2; out.output_native_height = 2;
    out.orientation_applied = 1;
    out.source_intent = SONY2FUJI_INTENT_FINAL;
    out.render_intent = SONY2FUJI_INTENT_PREVIEW;
    out.decode_revision = 1;
    out.source_headroom = 2.0f;
    out.owner_token = pair->token;
    return out;
}

sony2fuji_status sony2fuji_hdr_decode(const char*, const sony2fuji_hdr_decode_options_v1*,
    sony2fuji_hdr_image_pair_v1* out, sony2fuji_hdr_diagnostic_v1*) {
    *out = makeMockPair();
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_hdr_decode_with_session(sony2fuji_session* s, const char* path,
    const sony2fuji_hdr_decode_options_v1* options, sony2fuji_hdr_image_pair_v1* out,
    sony2fuji_hdr_diagnostic_v1* diagnostic) {
    return runHdrWithSessionCallbacks(s, [&] {
        return sony2fuji_hdr_decode(path, options, out, diagnostic);
    });
}
sony2fuji_status sony2fuji_hdr_decode_camera_raw_json(sony2fuji_session* s, const char*,
    const sony2fuji_hdr_decode_options_v1*, const char* edit_state_json,
    sony2fuji_hdr_image_pair_v1* out, sony2fuji_hdr_diagnostic_v1*) {
    SessionCallScope scope(s);
    if (!edit_state_json || !*edit_state_json) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    *out = makeMockPair();
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_hdr_decode_proraw(sony2fuji_session* s, const char*, const sony2fuji_hdr_decode_options_v1*,
    const char*, sony2fuji_hdr_image_pair_v1* out, sony2fuji_hdr_diagnostic_v1*) {
    SessionCallScope scope(s);
    *out = makeMockPair();
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_hdr_export_proraw_json(sony2fuji_session* s, const char*,
    const sony2fuji_hdr_render_options_v1*, const char* edit_state_json,
    const sony2fuji_hdr_export_config_v1*, uint32_t, const char*, const char*,
    sony2fuji_hdr_stream_result_v1*, sony2fuji_hdr_diagnostic_v1*) {
    SessionCallScope scope(s);
    if (!edit_state_json || !*edit_state_json) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_hdr_export_raster_stream_json(sony2fuji_session* s, const char*,
    const sony2fuji_hdr_render_options_v1*, const char* edit_state_json,
    const sony2fuji_hdr_export_config_v1*, uint32_t, const char*, const char*,
    sony2fuji_hdr_stream_result_v1*, sony2fuji_hdr_diagnostic_v1*) {
    SessionCallScope scope(s);
    if (!edit_state_json || !*edit_state_json) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_hdr_render_json(sony2fuji_session* s, const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_render_options_v1* options, const char* edit_state_json,
    sony2fuji_hdr_image_pair_v1* result, sony2fuji_hdr_diagnostic_v1*) {
    SessionCallScope scope(s);
    if (!edit_state_json || !*edit_state_json) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    bool validSource = false;
    {
        std::unique_lock<std::mutex> lock(gCoreMutex);
        if (gCapturePayloads) {
            if (options) gCapturedHdrRenderOptions = *options;
            gCapturedHdrEditStateJson = edit_state_json;
        }
        auto it = gMockPairs.find(source ? source->owner_token : 0);
        validSource = (it != gMockPairs.end() && !it->second->released);
        if (validSource) {
            gActiveHdrRenders++;
            if (gActiveHdrRenders > gMaxConcurrentHdrRenders) gMaxConcurrentHdrRenders = gActiveHdrRenders;
            gCoreCv.notify_all();
            if (gTargetConcurrentHdrRenders > 0) {
                if (!gCoreCv.wait_for(lock, std::chrono::milliseconds(1500),
                        [] { return gMaxConcurrentHdrRenders >= gTargetConcurrentHdrRenders; })) {
                    gHdrRenderTimedOut = true;
                }
            }
            gActiveHdrRenders--;
            gCoreCv.notify_all();
        }
    }
    require(validSource, "HDR render source released during use");
    *result = makeMockPair();
    return SONY2FUJI_STATUS_OK;
}
static void fillMockHdrRoiResult(sony2fuji_hdr_roi_result_v1* out_roi) {
    if (!out_roi) return;
    out_roi->native_x0 = 0; out_roi->native_y0 = 0;
    out_roi->native_x1 = 2; out_roi->native_y1 = 2;
    out_roi->full_native_width = 2; out_roi->full_native_height = 2;
    out_roi->is_proxy = 0;
}
sony2fuji_status sony2fuji_hdr_render_roi_json(sony2fuji_session* s, const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_render_options_v1* options, const char* edit_state_json, const sony2fuji_hdr_roi_v1*,
    sony2fuji_hdr_image_pair_v1* result, sony2fuji_hdr_roi_result_v1* out_roi, sony2fuji_hdr_diagnostic_v1* diag) {
    fillMockHdrRoiResult(out_roi);
    return sony2fuji_hdr_render_json(s, source, options, edit_state_json, result, diag);
}
sony2fuji_status sony2fuji_hdr_render_camera_raw_roi_json(sony2fuji_session* s, const char*,
    const sony2fuji_hdr_render_options_v1*, const char* edit_state_json, const sony2fuji_hdr_roi_v1*,
    sony2fuji_hdr_image_pair_v1* result, sony2fuji_hdr_roi_result_v1* out_roi,
    sony2fuji_hdr_diagnostic_v1*) {
    SessionCallScope scope(s);
    if (!edit_state_json || !*edit_state_json) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    *result = makeMockPair();
    fillMockHdrRoiResult(out_roi);
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_hdr_render_file_roi_json(sony2fuji_session* s, const char*,
    const sony2fuji_hdr_render_options_v1*, const char* edit_state_json, const sony2fuji_hdr_roi_v1*,
    sony2fuji_hdr_image_pair_v1* result, sony2fuji_hdr_roi_result_v1* out_roi,
    sony2fuji_hdr_diagnostic_v1*) {
    SessionCallScope scope(s);
    if (!edit_state_json || !*edit_state_json) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    *result = makeMockPair();
    fillMockHdrRoiResult(out_roi);
    return SONY2FUJI_STATUS_OK;
}
void sony2fuji_hdr_clear_session_cache(sony2fuji_session* s) {
    if (s) { SessionCallScope scope(s); }
}
sony2fuji_status sony2fuji_hdr_create_hsl_probe_json(sony2fuji_session* s, const sony2fuji_hdr_image_pair_v1*,
    const sony2fuji_hdr_render_options_v1*, const char* edit_state_json, uint64_t, uint64_t,
    sony2fuji_hsl_probe** out, sony2fuji_hdr_diagnostic_v1*) {
    SessionCallScope scope(s);
    if (!edit_state_json || !*edit_state_json || !out) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    *out = new sony2fuji_hsl_probe{};
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_apply_params_json(sony2fuji_session* s, const char* edit_state_json) {
    SessionCallScope scope(s);
    if (!edit_state_json || !*edit_state_json) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_apply_params_binary(sony2fuji_session* s, const void* frame_bytes, size_t byte_size) {
    SessionCallScope scope(s);
    if (!frame_bytes || byte_size < 12) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    const auto* b = static_cast<const uint8_t*>(frame_bytes);
    if (b[0] != 'R' || b[1] != 'F' || b[2] != 'B' || b[3] != '1') return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_session_render_committed(sony2fuji_session* s,
    const sony2fuji_render_options_v1* options, sony2fuji_buffer* out, sony2fuji_viewport_roi_result* roi) {
    return sony2fuji_session_render(s, options, "{\"committed\":true}", out, roi);
}
sony2fuji_status sony2fuji_gpu_query_surface_caps(uint32_t, sony2fuji_gpu_surface_caps_v1* out_caps) {
    if (!out_caps) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    out_caps->supported_surface_kinds = 0u;
    return SONY2FUJI_STATUS_OK;
}
uint32_t sony2fuji_executor_recommended_concurrency(uint32_t stage_kind) {
    if (stage_kind == SONY2FUJI_EXECUTOR_STAGE_DEVELOP) return 1u;
    return 2u;
}
sony2fuji_status sony2fuji_session_render_surface(sony2fuji_session* s,
    const sony2fuji_render_options_v1* options, const char* edit_state_json,
    const sony2fuji_gpu_surface_desc_v1* target_surface,
    sony2fuji_image_stats_result_v1*, sony2fuji_viewport_roi_result*) {
    SessionCallScope scope(s);
    if (!options || !target_surface || !edit_state_json || !*edit_state_json) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return SONY2FUJI_STATUS_UNSUPPORTED;
}
sony2fuji_status sony2fuji_session_render_surface_committed(sony2fuji_session* s,
    const sony2fuji_render_options_v1* options,
    const sony2fuji_gpu_surface_desc_v1* target_surface,
    sony2fuji_image_stats_result_v1* out_stats, sony2fuji_viewport_roi_result* out_roi) {
    return sony2fuji_session_render_surface(s, options, "{\"committed\":true}", target_surface, out_stats, out_roi);
}
sony2fuji_status sony2fuji_hdr_display_surface(
    const sony2fuji_hdr_buffer_v1*, const sony2fuji_hdr_buffer_v1*,
    float, float, uint32_t, const sony2fuji_gpu_surface_desc_v1*) {
    return SONY2FUJI_STATUS_UNSUPPORTED;
}
sony2fuji_status sony2fuji_session_create_hsl_probe_committed(sony2fuji_session* s,
    const sony2fuji_render_options_v1*, uint64_t, uint64_t, sony2fuji_hsl_probe** out) {
    SessionCallScope scope(s);
    if (!out) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    *out = new sony2fuji_hsl_probe{};
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_hdr_geometry_size_committed(const sony2fuji_session* s,
    uint32_t nw, uint32_t nh, const sony2fuji_hdr_render_options_v1*, uint32_t* w, uint32_t* h,
    sony2fuji_hdr_diagnostic_v1*) {
    SessionCallScope scope(const_cast<sony2fuji_session*>(s));
    if (!w || !h || nw == 0 || nh == 0) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    *w = nw; *h = nh;
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_hdr_decode_camera_raw_committed(sony2fuji_session* s, const char* file,
    const sony2fuji_hdr_decode_options_v1*, sony2fuji_hdr_image_pair_v1* result, sony2fuji_hdr_diagnostic_v1*) {
    SessionCallScope scope(s);
    if (!file || !*file || !result) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    *result = makeMockPair();
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_hdr_render_committed(sony2fuji_session* s, const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_render_options_v1* options, sony2fuji_hdr_image_pair_v1* result,
    sony2fuji_hdr_diagnostic_v1* diag) {
    return sony2fuji_hdr_render_json(s, source, options, "{\"committed\":true}", result, diag);
}
sony2fuji_status sony2fuji_hdr_render_roi_committed(sony2fuji_session* s, const sony2fuji_hdr_image_pair_v1* source,
    const sony2fuji_hdr_render_options_v1* options, const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_image_pair_v1* result, sony2fuji_hdr_roi_result_v1* out_roi, sony2fuji_hdr_diagnostic_v1* diag) {
    fillMockHdrRoiResult(out_roi);
    (void)roi;
    return sony2fuji_hdr_render_json(s, source, options, "{\"committed\":true}", result, diag);
}
sony2fuji_status sony2fuji_hdr_render_camera_raw_roi_committed(sony2fuji_session* s, const char* file,
    const sony2fuji_hdr_render_options_v1* options, const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_image_pair_v1* result, sony2fuji_hdr_roi_result_v1* out_roi, sony2fuji_hdr_diagnostic_v1* diag) {
    return sony2fuji_hdr_render_camera_raw_roi_json(s, file, options, "{\"committed\":true}", roi, result, out_roi, diag);
}
sony2fuji_status sony2fuji_hdr_render_file_roi_committed(sony2fuji_session* s, const char* file,
    const sony2fuji_hdr_render_options_v1* options, const sony2fuji_hdr_roi_v1* roi,
    sony2fuji_hdr_image_pair_v1* result, sony2fuji_hdr_roi_result_v1* out_roi, sony2fuji_hdr_diagnostic_v1* diag) {
    return sony2fuji_hdr_render_file_roi_json(s, file, options, "{\"committed\":true}", roi, result, out_roi, diag);
}
sony2fuji_status sony2fuji_hdr_roi_source_bounds_committed(const sony2fuji_session* s,
    uint32_t w, uint32_t h, const sony2fuji_hdr_render_options_v1*, const sony2fuji_hdr_roi_v1*,
    sony2fuji_hdr_roi_source_bounds_v1* out_bounds, sony2fuji_hdr_diagnostic_v1*) {
    SessionCallScope scope(const_cast<sony2fuji_session*>(s));
    if (!out_bounds || w == 0 || h == 0) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    out_bounds->native_x0 = 0; out_bounds->native_y0 = 0;
    out_bounds->native_x1 = w; out_bounds->native_y1 = h;
    out_bounds->full_native_width = w; out_bounds->full_native_height = h;
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_hdr_create_hsl_probe_committed(sony2fuji_session* s, const sony2fuji_hdr_image_pair_v1*,
    const sony2fuji_hdr_render_options_v1*, uint64_t, uint64_t, sony2fuji_hsl_probe** out,
    sony2fuji_hdr_diagnostic_v1*) {
    SessionCallScope scope(s);
    if (!out) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    *out = new sony2fuji_hsl_probe{};
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_hdr_analyze_luminance(
    const sony2fuji_hdr_buffer_v1* source,
    uint32_t out_bins[SONY2FUJI_HDR_LUMINANCE_BINS],
    uint32_t* out_above_white_count,
    float* out_peak_luminance) {
    if (!source || !source->data || !out_bins || !out_above_white_count || !out_peak_luminance ||
        source->width == 0 || source->height == 0 ||
        source->pixel_format != SONY2FUJI_HDR_RGB32F_LINEAR ||
        source->stride_bytes < static_cast<uint64_t>(source->width) * 3u * sizeof(float)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    std::fill_n(out_bins, SONY2FUJI_HDR_LUMINANCE_BINS, 0u);
    uint32_t above = 0;
    float peak = 1.0f;
    for (uint32_t y = 0; y < source->height; ++y) {
        const auto* row = reinterpret_cast<const float*>(
            static_cast<const uint8_t*>(source->data) + static_cast<size_t>(y) * source->stride_bytes);
        for (uint32_t x = 0; x < source->width; ++x) {
            const float r = row[x * 3 + 0];
            const float g = row[x * 3 + 1];
            const float b = row[x * 3 + 2];
            if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b)) {
                return SONY2FUJI_STATUS_INVALID_ARGUMENT;
            }
            const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            if (lum > 1.0f) above++;
            if (lum > peak) peak = lum;
            out_bins[lum > 1.0f ? 160 : 128]++;
        }
    }
    *out_above_white_count = above;
    *out_peak_luminance = peak;
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_status sony2fuji_hdr_display_into(
    const sony2fuji_hdr_buffer_v1* hdr,
    const sony2fuji_hdr_buffer_v1* sdr,
    float display_headroom,
    float content_headroom,
    uint32_t flags,
    void* dst,
    uint64_t dst_size_bytes,
    uint64_t dst_stride_bytes) {
    (void)display_headroom;
    (void)content_headroom;
    (void)flags;
    if (!hdr || !hdr->data || !sdr || !sdr->data || !dst ||
        hdr->width == 0 || hdr->height == 0 ||
        sdr->width != hdr->width || sdr->height != hdr->height ||
        hdr->pixel_format != SONY2FUJI_HDR_RGB32F_LINEAR ||
        sdr->pixel_format != SONY2FUJI_HDR_RGB32F_LINEAR ||
        hdr->stride_bytes < static_cast<uint64_t>(hdr->width) * 3u * sizeof(float) ||
        sdr->stride_bytes < static_cast<uint64_t>(sdr->width) * 3u * sizeof(float) ||
        dst_stride_bytes < static_cast<uint64_t>(hdr->width) * 8u) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    const uint64_t needed = static_cast<uint64_t>(hdr->height - 1u) * dst_stride_bytes +
        static_cast<uint64_t>(hdr->width) * 8u;
    if (dst_size_bytes < needed) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    for (uint32_t y = 0; y < hdr->height; ++y) {
        const auto* hdrRow = reinterpret_cast<const float*>(
            static_cast<const uint8_t*>(hdr->data) + static_cast<size_t>(y) * hdr->stride_bytes);
        const auto* sdrRow = reinterpret_cast<const float*>(
            static_cast<const uint8_t*>(sdr->data) + static_cast<size_t>(y) * sdr->stride_bytes);
        auto* dstRow = reinterpret_cast<uint16_t*>(
            static_cast<uint8_t*>(dst) + static_cast<size_t>(y) * dst_stride_bytes);
        for (uint32_t x = 0; x < hdr->width; ++x) {
            for (int c = 0; c < 3; ++c) {
                const float hv = hdrRow[x * 3 + c];
                const float sv = sdrRow[x * 3 + c];
                if (!std::isfinite(hv) || !std::isfinite(sv)) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
                if (hv > 65504.0f || hv < -65504.0f) return SONY2FUJI_STATUS_PROCESSING_ERROR;
                dstRow[x * 4 + c] = static_cast<uint16_t>(std::max(0.0f, std::min(65535.0f, hv * 100.0f + 0.5f)));
            }
            dstRow[x * 4 + 3] = 0x3c00u;
        }
    }
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_status sony2fuji_hdr_encode_rgba8_into(
    const sony2fuji_hdr_buffer_v1* source, void* dst, uint64_t dst_size_bytes, uint64_t dst_stride_bytes) {
    if (!source || !source->data || !dst || source->width == 0 || source->height == 0) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    const uint64_t needed = static_cast<uint64_t>(source->height - 1u) * dst_stride_bytes +
        static_cast<uint64_t>(source->width) * 4u;
    if (dst_size_bytes < needed) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    for (uint32_t y = 0; y < source->height; ++y) {
        const auto* srcRow = reinterpret_cast<const float*>(
            static_cast<const uint8_t*>(source->data) + static_cast<size_t>(y) * source->stride_bytes);
        auto* dstRow = static_cast<uint8_t*>(dst) + static_cast<size_t>(y) * dst_stride_bytes;
        for (uint32_t x = 0; x < source->width; ++x) {
            for (int c = 0; c < 3; ++c) {
                const float v = srcRow[x * 3 + c];
                if (!std::isfinite(v)) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
                const float clamped = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
                dstRow[x * 4 + c] = static_cast<uint8_t>(clamped * 255.0f + 0.5f);
            }
            dstRow[x * 4 + 3] = 255;
        }
    }
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_hdr_estimate_auto_exposure(const sony2fuji_hdr_image_pair_v1*, float, float, float* ev,
    sony2fuji_hdr_diagnostic_v1*) {
    *ev = 0.0f;
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_hdr_export_jpeg(const sony2fuji_hdr_image_pair_v1* image,
    const sony2fuji_hdr_export_config_v1*, const char*, sony2fuji_hdr_diagnostic_v1*) {
    const uint64_t token = image ? image->owner_token : 0;
    bool validBefore = false;
    bool validAfter = false;
    {
        std::unique_lock<std::mutex> lock(gCoreMutex);
        auto it = gMockPairs.find(token);
        validBefore = (it != gMockPairs.end() && !it->second->released);
        if (validBefore) {
            if (gHoldHdrExportToken == token) {
                gHdrExportEntered = true;
                gCoreCv.notify_all();
                gCoreCv.wait_for(lock, std::chrono::milliseconds(2000), [] { return gReleaseHdrExport; });
            }
            auto checkAfter = gMockPairs.find(token);
            validAfter = (checkAfter != gMockPairs.end() && !checkAfter->second->released);
        }
    }
    require(validBefore, "HDR export_jpeg source released before/during export");
    require(validAfter, "HDR export_jpeg UAF on owner_token");
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_hdr_export_jpeg_with_session(sony2fuji_session* s,
    const sony2fuji_hdr_image_pair_v1* image, const sony2fuji_hdr_export_config_v1* config,
    const char* path, sony2fuji_hdr_diagnostic_v1* diagnostic) {
    return runHdrWithSessionCallbacks(s, [&] {
        return sony2fuji_hdr_export_jpeg(image, config, path, diagnostic);
    });
}
sony2fuji_status sony2fuji_hdr_export_sdr(const sony2fuji_hdr_image_pair_v1*, const sony2fuji_hdr_sdr_export_config_v1*,
    const char*, sony2fuji_hdr_diagnostic_v1*) { return SONY2FUJI_STATUS_OK; }
sony2fuji_status sony2fuji_hdr_export_sdr_with_session(sony2fuji_session* s,
    const sony2fuji_hdr_image_pair_v1* image, const sony2fuji_hdr_sdr_export_config_v1* config,
    const char* path, sony2fuji_hdr_diagnostic_v1* diagnostic) {
    return runHdrWithSessionCallbacks(s, [&] {
        return sony2fuji_hdr_export_sdr(image, config, path, diagnostic);
    });
}
void sony2fuji_hdr_release_pair(sony2fuji_hdr_image_pair_v1* image) {
    if (!image || image->owner_token == 0) return;
    std::lock_guard<std::mutex> lock(gCoreMutex);
    auto it = gMockPairs.find(image->owner_token);
    if (it != gMockPairs.end()) {
        it->second->released = true;
        gMockPairs.erase(it);
        gHdrPairReleaseCount++;
    }
    image->owner_token = 0;
    gCoreCv.notify_all();
}
sony2fuji_status sony2fuji_point_color_preview_swatch(
    float,
    float,
    float,
    float,
    float,
    float,
    float* out_src_rgb,
    float* out_shifted_rgb) {
    if (!out_src_rgb || !out_shifted_rgb) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    for (int i = 0; i < 3; ++i) {
        out_src_rgb[i] = 0.5f;
        out_shifted_rgb[i] = 0.5f;
    }
    return SONY2FUJI_STATUS_OK;
}
sony2fuji_status sony2fuji_render_sharpen_mask_preview(
    const sony2fuji_buffer* source,
    float radius,
    float masking,
    sony2fuji_buffer* out_mask
) {
    if (!source || !source->data || !out_mask || source->width == 0 || source->height == 0 ||
        !std::isfinite(radius) || !std::isfinite(masking)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    const size_t minStride = static_cast<size_t>(source->width) * 4u;
    const size_t srcStride = source->stride_bytes == 0 ? minStride : static_cast<size_t>(source->stride_bytes);
    if (srcStride < minStride ||
        static_cast<size_t>(source->height) > SIZE_MAX / srcStride ||
        source->size_bytes < srcStride * static_cast<size_t>(source->height)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    std::memset(out_mask, 0, sizeof(*out_mask));
    const size_t outSize = minStride * static_cast<size_t>(source->height);
    auto* dst = static_cast<uint8_t*>(std::malloc(outSize));
    if (!dst) return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    const auto* srcBytes = static_cast<const uint8_t*>(source->data);
    const float clamped = masking < 0.0f ? 255.0f : (masking > 100.0f ? 55.0f : 255.0f - masking * 2.0f);
    const uint8_t fill = static_cast<uint8_t>(clamped);
    for (uint32_t y = 0; y < source->height; ++y) {
        const uint8_t* rowSrc = srcBytes + static_cast<size_t>(y) * srcStride;
        uint8_t* rowDst = dst + static_cast<size_t>(y) * minStride;
        for (uint32_t x = 0; x < source->width; ++x) {
            const uint8_t lum = rowSrc[x * 4u];
            const uint8_t v = (lum > 200 || masking <= 0.0f) ? fill : 0;
            rowDst[x * 4u + 0] = v;
            rowDst[x * 4u + 1] = v;
            rowDst[x * 4u + 2] = v;
            rowDst[x * 4u + 3] = 255;
        }
    }
    out_mask->data = dst;
    out_mask->size_bytes = outSize;
    out_mask->width = source->width;
    out_mask->height = source->height;
    out_mask->stride_bytes = static_cast<uint32_t>(minStride);
    out_mask->pixel_format = SONY2FUJI_PIXEL_RGBA8;
    return SONY2FUJI_STATUS_OK;
}

}

namespace {

sony2fuji_session* singleLiveSessionPtr() {
    sony2fuji_session* ptr = nullptr;
    size_t count = 0;
    {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        count = gMockSessions.size();
        if (count == 1) ptr = gMockSessions.begin()->first;
    }
    require(count == 1, "Expected 1 mock session");
    return ptr;
}

jobject callNativeProcess(JNIEnv* env, jlong id, const std::string& path, jint edge, jlong generation,
    jobject reusableBitmap = nullptr) {
    return Java_com_rawlab_android_engine_NativeProcessor_nativeProcess(
        env, nullptr, id,
        makeJString(R"({"schema_version":17,"processing":{"family":"rawlab","version":3,"quality":"standard"}})"),
        makeJString(path), nullptr, 0, 0, 0,
        nullptr, 0, edge, 0, JNI_FALSE, edge > 0 ? JNI_TRUE : JNI_FALSE, reusableBitmap, generation, nullptr);
}

jobject callNativeAutoExposure(JNIEnv* env, jlong id, const std::string& path) {
    Java_com_rawlab_android_engine_NativeProcessor_nativeAutoExposure(
        env, nullptr, id,
        makeJString(R"({"schema_version":17,"processing":{"family":"rawlab","version":3,"quality":"standard"}})"),
        makeJString(path), nullptr, 0, 0, 0);
    return nullptr;
}

void testCrossSessionProcessConcurrency() {
    resetMocks();
    LocalEnv envMain;
    const jlong s1 = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(envMain.ptr(), nullptr, 0);
    const jlong s2 = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(envMain.ptr(), nullptr, 0);
    require(s1 > 0 && s2 > 0 && s1 != s2, "Failed to create two distinct sessions");

    {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        gTargetConcurrentProcesses = 2;
    }

    jobject frame1 = nullptr, frame2 = nullptr;
    ThreadJniException ex1{}, ex2{};

    std::thread t1([&] {
        LocalEnv env;
        frame1 = callNativeProcess(env.ptr(), s1, "a.dng", 64, -1);
        ex1 = consumeException();
    });
    ThreadJoiner j1{t1};

    bool entered = false;
    {
        std::unique_lock<std::mutex> lock(gCoreMutex);
        entered = gCoreCv.wait_for(lock, std::chrono::milliseconds(1500),
            [] { return !gEnteredProcessSessions.empty(); });
    }
    require(entered, "Session 1 never entered sony2fuji_process");

    std::thread t2([&] {
        LocalEnv env;
        frame2 = callNativeProcess(env.ptr(), s2, "b.dng", 64, -1);
        ex2 = consumeException();
    });
    ThreadJoiner j2{t2};

    t1.join();
    t2.join();

    require(!gProcessBarrierTimedOut,
        "Global sessionsMutex serialized independent sessions inside sony2fuji_process (maxConcurrent=" +
        std::to_string(gMaxConcurrentProcesses) + ")");
    require(gMaxConcurrentProcesses == 2,
        "Expected 2 concurrent sessions in sony2fuji_process, got " + std::to_string(gMaxConcurrentProcesses));
    require(!ex1.active && !ex2.active, "Concurrent sessions must not raise JNI exceptions");
    require(frame1 != nullptr && frame2 != nullptr, "Both concurrent nativeProcess calls must return frames");

    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(envMain.ptr(), nullptr, s1);
    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(envMain.ptr(), nullptr, s2);
    require(gSessionDestroyCount == 2, "Both sessions must be destroyed");
    std::cout << "PASS: testCrossSessionProcessConcurrency (maxConcurrentProcesses=" << gMaxConcurrentProcesses << ")" << std::endl;
}

void testPostRenderHistogramDoesNotBlockOtherSessions() {
    resetMocks();
    LocalEnv envMain;
    const jlong s1 = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(envMain.ptr(), nullptr, 0);
    const jlong s2 = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(envMain.ptr(), nullptr, 0);

    {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        gStallAnalyzeOnWidth = 97;
    }

    jobject frame1 = nullptr;
    ThreadJniException ex1{};
    std::thread t1([&] {
        LocalEnv env;
        frame1 = callNativeProcess(env.ptr(), s1, "slow-hist.dng", 97, -1);
        ex1 = consumeException();
    });
    ThreadJoiner j1{t1};

    bool analyzeEntered = false;
    {
        std::unique_lock<std::mutex> lock(gCoreMutex);
        analyzeEntered = gCoreCv.wait_for(lock, std::chrono::milliseconds(1500), [] { return gAnalyzeEntered; });
    }
    require(analyzeEntered, "Session 1 did not enter post-render sony2fuji_analyze_image");

    std::atomic<bool> fastWorkDone{false};
    std::thread t2([&] {
        LocalEnv env;
        const jlong s3 = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(env.ptr(), nullptr, 0);
        require(s3 > 0 && !env.ptr()->ExceptionCheck(), "nativeCreate blocked behind histogram");
        Java_com_rawlab_android_engine_NativeProcessor_nativeSetGpuMode(env.ptr(), nullptr, s3, 1);
        require(!env.ptr()->ExceptionCheck(), "nativeSetGpuMode blocked behind histogram");
        jobject f2 = callNativeProcess(env.ptr(), s2, "fast-preview.dng", 64, -1);
        require(f2 != nullptr && !env.ptr()->ExceptionCheck(), "Session 2 preview failed while session 1 analyzed");
        Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(env.ptr(), nullptr, s3);
        {
            std::lock_guard<std::mutex> lock(gCoreMutex);
            fastWorkDone.store(true, std::memory_order_release);
            gCoreCv.notify_all();
        }
    });
    ThreadJoiner j2{t2};

    {
        std::unique_lock<std::mutex> lock(gCoreMutex);
        const bool completed = gCoreCv.wait_for(lock, std::chrono::milliseconds(1500),
            [&] { return fastWorkDone.load(std::memory_order_acquire); });
        if (!completed) {
            gReleaseAnalyze = true;
            gCoreCv.notify_all();
            lock.unlock();
            t1.join();
            t2.join();
            failTest("Session 2/3 blocked on global sessionsMutex while session 1 ran post-render histogram");
        }
        gReleaseAnalyze = true;
        gCoreCv.notify_all();
    }

    t1.join();
    t2.join();
    require(frame1 != nullptr && !ex1.active, "Stalled session 1 should succeed cleanly after histogram release");
    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(envMain.ptr(), nullptr, s1);
    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(envMain.ptr(), nullptr, s2);
    std::cout << "PASS: testPostRenderHistogramDoesNotBlockOtherSessions" << std::endl;
}

void testLifecycleDestroyAndSameSessionSerialization() {
    resetMocks();
    LocalEnv envMain;
    const jlong s1 = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(envMain.ptr(), nullptr, 0);
    sony2fuji_session* s1Ptr = singleLiveSessionPtr();
    const jlong s2 = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(envMain.ptr(), nullptr, 0);

    {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        gHoldProcessForSession = s1Ptr;
    }

    jobject f1 = nullptr;
    ThreadJniException ex1{};
    std::thread t1([&] {
        LocalEnv env;
        f1 = callNativeProcess(env.ptr(), s1, "busy.dng", 64, -1);
        ex1 = consumeException();
    });
    ThreadJoiner j1{t1};

    bool s1EnteredA = false;
    {
        std::unique_lock<std::mutex> lock(gCoreMutex);
        s1EnteredA = gCoreCv.wait_for(lock, std::chrono::milliseconds(1500),
            [&] { return gEnteredProcessSessions.count(s1Ptr) == 1; });
    }
    require(s1EnteredA, "Session 1 did not enter held sony2fuji_process");

    std::atomic<bool> tSameReady{false};
    ThreadJniException exSame{};
    std::thread tSame([&] {
        LocalEnv env;
        tSameReady.store(true, std::memory_order_release);
        callNativeAutoExposure(env.ptr(), s1, "busy.dng");
        exSame = consumeException();
    });
    ThreadJoiner jSame{tSame};
    while (!tSameReady.load(std::memory_order_acquire)) std::this_thread::yield();
    std::this_thread::yield();

    {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        gReleaseHeldProcess = true;
        gCoreCv.notify_all();
    }
    t1.join();
    tSame.join();
    require(f1 != nullptr && !ex1.active && !exSame.active, "Serialized calls on same session must succeed");
    int s1MaxCalls = 0;
    {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        s1MaxCalls = gMockSessions.at(s1Ptr)->maxConcurrentCalls;
    }
    require(s1MaxCalls == 1,
        "Same session suffered concurrent native calls! maxConcurrentCalls=" +
        std::to_string(s1MaxCalls));

    {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        gEnteredProcessSessions.clear();
        gReleaseHeldProcess = false;
        gHoldProcessForSession = s1Ptr;
        gSessionDestroyCount = 0;
    }

    std::thread tBusy([&] {
        LocalEnv env;
        f1 = callNativeProcess(env.ptr(), s1, "busy2.dng", 64, -1);
        ex1 = consumeException();
    });
    ThreadJoiner jBusy{tBusy};
    bool s1EnteredB = false;
    {
        std::unique_lock<std::mutex> lock(gCoreMutex);
        s1EnteredB = gCoreCv.wait_for(lock, std::chrono::milliseconds(1500),
            [&] { return gEnteredProcessSessions.count(s1Ptr) == 1; });
    }
    require(s1EnteredB, "Session 1 did not enter held sony2fuji_process (part B)");

    std::atomic<bool> destroyDone{false};
    std::thread tDestroy([&] {
        LocalEnv env;
        Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(env.ptr(), nullptr, s1);
        destroyDone.store(true, std::memory_order_release);
    });
    ThreadJoiner jDestroy{tDestroy};

    const auto deadline = Clock::now() + std::chrono::milliseconds(1500);
    while (Java_com_rawlab_android_engine_NativeProcessor_nativeCancellationGeneration(envMain.ptr(), nullptr, s1) != -1) {
        if (Clock::now() >= deadline) {
            {
                std::lock_guard<std::mutex> lock(gCoreMutex);
                gReleaseHeldProcess = true;
                gCoreCv.notify_all();
            }
            tBusy.join();
            tDestroy.join();
            failTest("nativeDestroy blocked on global sessionsMutex while s1 was active in sony2fuji_process");
        }
        std::this_thread::yield();
    }

    require(!destroyDone.load(std::memory_order_acquire),
        "nativeDestroy must not return while s1 is still active inside sony2fuji_process");
    int destroyCountBefore = -1;
    {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        destroyCountBefore = gSessionDestroyCount;
    }
    require(destroyCountBefore == 0, "sony2fuji_session_destroy ran prematurely while call was still in flight");

    callNativeProcess(envMain.ptr(), s1, "late.dng", 64, -1);
    auto lateEx = consumeException();
    require(lateEx.active && lateEx.message == "Processor is closed",
        "Late call after nativeDestroy removal must throw Processor is closed immediately");

    const jlong s3 = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(envMain.ptr(), nullptr, 0);
    require(s3 > 0 && !envMain.ptr()->ExceptionCheck(), "nativeCreate failed while s1 destroying");
    jobject f2 = callNativeProcess(envMain.ptr(), s2, "independent.dng", 64, -1);
    require(f2 != nullptr && !envMain.ptr()->ExceptionCheck(), "s2 nativeProcess failed while s1 destroying");
    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(envMain.ptr(), nullptr, s3);
    int destroyCountS3 = -1;
    {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        destroyCountS3 = gSessionDestroyCount;
    }
    require(destroyCountS3 == 1, "s3 must destroy immediately while s1 is still busy/destroying");

    {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        gReleaseHeldProcess = true;
        gCoreCv.notify_all();
    }
    tBusy.join();
    tDestroy.join();
    require(destroyDone.load(), "tDestroy must finish once tBusy completes");
    require(!ex1.active && f1 != nullptr, "In-flight s1 call started before destroy should complete cleanly");
    int destroyCountS1 = -1;
    {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        destroyCountS1 = gSessionDestroyCount;
    }
    require(destroyCountS1 == 2, "s1 sony2fuji_session_destroy must complete before nativeDestroy returns");

    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(envMain.ptr(), nullptr, s2);
    require(gSessionDestroyCount == 3, "Final s2 destroy count mismatch");
    std::cout << "PASS: testLifecycleDestroyAndSameSessionSerialization" << std::endl;
}

void testCancellationUnderContention() {
    resetMocks();
    LocalEnv envMain;
    const jlong s1 = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(envMain.ptr(), nullptr, 0);
    sony2fuji_session* s1Ptr = singleLiveSessionPtr();
    const jlong gen = Java_com_rawlab_android_engine_NativeProcessor_nativeCancellationGeneration(envMain.ptr(), nullptr, s1);
    require(gen == 0, "Initial generation must be 0");

    {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        gHoldProcessForSession = s1Ptr;
    }

    jobject cancelledFrame = nullptr;
    ThreadJniException ex{};
    std::thread t1([&] {
        LocalEnv env;
        cancelledFrame = callNativeProcess(env.ptr(), s1, "cancel.dng", 64, gen);
        ex = consumeException();
    });
    ThreadJoiner j1{t1};

    bool registered = false;
    {
        std::unique_lock<std::mutex> lock(gCoreMutex);
        registered = gCoreCv.wait_for(lock, std::chrono::milliseconds(1500), [&] {
            auto it = gMockSessions.find(s1Ptr);
            return gEnteredProcessSessions.count(s1Ptr) == 1 && it != gMockSessions.end() && it->second->cancelCb != nullptr;
        });
    }
    require(registered, "Session 1 did not register cancellation callback inside sony2fuji_process");

    Java_com_rawlab_android_engine_NativeProcessor_nativeCancelPreview(envMain.ptr(), nullptr, s1);
    require(Java_com_rawlab_android_engine_NativeProcessor_nativeCancellationGeneration(envMain.ptr(), nullptr, s1) == gen + 1,
        "Generation must bump immediately");

    int cancelResult = 0;
    {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        auto* cb = gMockSessions.at(s1Ptr)->cancelCb;
        void* ctx = gMockSessions.at(s1Ptr)->cancelCtx;
        cancelResult = (cb && cb(ctx) == 1) ? 1 : 0;
        gReleaseHeldProcess = true;
        gCoreCv.notify_all();
    }
    require(cancelResult == 1, "Registered C cancellation callback must reflect bump immediately");

    t1.join();
    require(cancelledFrame == nullptr, "Cancelled render must not return a frame");
    require(ex.active && ex.className == "com/rawlab/android/engine/NativeProcessingException" &&
        ex.status == SONY2FUJI_STATUS_CANCELLED,
        "Cancelled call must throw NativeProcessingException(CANCELLED)");

    {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        gHoldProcessForSession = nullptr;
    }
    const jlong nextGen = Java_com_rawlab_android_engine_NativeProcessor_nativeCancellationGeneration(envMain.ptr(), nullptr, s1);
    jobject nextFrame = callNativeProcess(envMain.ptr(), s1, "reuse.dng", 64, nextGen);
    auto nextEx = consumeException();
    require(nextFrame != nullptr && !nextEx.active, "Session must remain reusable after cancellation");

    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(envMain.ptr(), nullptr, s1);
    std::cout << "PASS: testCancellationUnderContention" << std::endl;
}

void testHdrCrossSessionRenderConcurrency() {
    resetMocks();
    LocalEnv envMain;
    const jlong s1 = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(envMain.ptr(), nullptr, 0);
    const jlong s2 = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(envMain.ptr(), nullptr, 0);

    const jlong p1 = Java_com_rawlab_android_engine_NativeHDRBridge_nativeDecode(envMain.ptr(), nullptr, 0, makeJString("hdr1.jpg"), 0, -1, nullptr);
    const jlong p2 = Java_com_rawlab_android_engine_NativeHDRBridge_nativeDecode(envMain.ptr(), nullptr, 0, makeJString("hdr2.jpg"), 0, -1, nullptr);
    require(p1 > 0 && p2 > 0 && !consumeException().active, "Failed to decode mock HDR pairs");

    {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        gTargetConcurrentHdrRenders = 2;
    }

    jlong out1 = 0, out2 = 0;
    ThreadJniException hdrEx1{}, hdrEx2{};

    std::thread h1([&] {
        LocalEnv env;
        out1 = Java_com_rawlab_android_engine_NativeHDRBridge_nativeRender(
            env.ptr(), nullptr, s1, p1, makeJString(R"({"processing":{"family":"rawlab_hdr","version":9}})"), 0, -1, nullptr);
        hdrEx1 = consumeException();
    });
    ThreadJoiner jh1{h1};
    std::thread h2([&] {
        LocalEnv env;
        out2 = Java_com_rawlab_android_engine_NativeHDRBridge_nativeRender(
            env.ptr(), nullptr, s2, p2, makeJString(R"({"processing":{"family":"rawlab_hdr","version":9}})"), 0, -1, nullptr);
        hdrEx2 = consumeException();
    });
    ThreadJoiner jh2{h2};
    h1.join();
    h2.join();

    require(!gHdrRenderTimedOut && gMaxConcurrentHdrRenders == 2,
        "HDR renders serialized across sessions/pairs (maxConcurrentHdrRenders=" +
        std::to_string(gMaxConcurrentHdrRenders) + ")");
    require(out1 > 0 && out2 > 0 && !hdrEx1.active && !hdrEx2.active, "Both concurrent HDR renders must succeed");

    Java_com_rawlab_android_engine_NativeHDRBridge_nativeRelease(envMain.ptr(), nullptr, out1);
    Java_com_rawlab_android_engine_NativeHDRBridge_nativeRelease(envMain.ptr(), nullptr, out2);
    Java_com_rawlab_android_engine_NativeHDRBridge_nativeRelease(envMain.ptr(), nullptr, p1);
    Java_com_rawlab_android_engine_NativeHDRBridge_nativeRelease(envMain.ptr(), nullptr, p2);
    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(envMain.ptr(), nullptr, s1);
    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(envMain.ptr(), nullptr, s2);
    std::cout << "PASS: testHdrCrossSessionRenderConcurrency (maxConcurrentHdrRenders=" << gMaxConcurrentHdrRenders << ")" << std::endl;
}

void testHdrPairReleaseDuringExportConcurrency() {
    resetMocks();
    LocalEnv envMain;
    const jlong s1 = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(envMain.ptr(), nullptr, 0);
    const jlong p1 = Java_com_rawlab_android_engine_NativeHDRBridge_nativeDecode(envMain.ptr(), nullptr, 0, makeJString("hdr1.jpg"), 0, -1, nullptr);
    require(p1 > 0 && !consumeException().active, "Failed to decode mock HDR pair");

    uint64_t out1Token = 0;
    const jlong exportPair = Java_com_rawlab_android_engine_NativeHDRBridge_nativeRender(
        envMain.ptr(), nullptr, s1, p1, makeJString(R"({"processing":{"family":"rawlab_hdr","version":9}})"), 0, -1, nullptr);
    require(exportPair > 0 && !consumeException().active, "Failed to produce exportPair");
    {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        uint64_t maxToken = 0;
        for (const auto& [tok, _] : gMockPairs) maxToken = std::max(maxToken, tok);
        out1Token = maxToken;
        gHoldHdrExportToken = out1Token;
        gHdrPairReleaseCount = 0;
    }

    ThreadJniException exportEx{};
    std::thread tExport([&] {
        LocalEnv env;
        Java_com_rawlab_android_engine_NativeHDRBridge_nativeExportJpeg(
            env.ptr(), nullptr, exportPair, 0, makeJString("src.jpg"), makeJString("out.jpg"), SONY2FUJI_HDR_COLOR_SRGB, -1, nullptr, 0, 95);
        exportEx = consumeException();
    });
    ThreadJoiner jExport{tExport};

    bool exportEntered = false;
    {
        std::unique_lock<std::mutex> lock(gCoreMutex);
        exportEntered = gCoreCv.wait_for(lock, std::chrono::milliseconds(1500), [] { return gHdrExportEntered; });
    }
    require(exportEntered, "nativeExportJpeg did not enter sony2fuji_hdr_export_jpeg");

    std::atomic<bool> releaseReturned{false};
    std::thread tRelease([&] {
        LocalEnv env;
        Java_com_rawlab_android_engine_NativeHDRBridge_nativeRelease(env.ptr(), nullptr, exportPair);
        releaseReturned.store(true, std::memory_order_release);
    });
    ThreadJoiner jRelease{tRelease};
    const auto relDeadline = Clock::now() + std::chrono::milliseconds(1500);
    while (!releaseReturned.load(std::memory_order_acquire)) {
        if (Clock::now() >= relDeadline) {
            {
                std::lock_guard<std::mutex> lock(gCoreMutex);
                gReleaseHdrExport = true;
                gCoreCv.notify_all();
            }
            tRelease.join();
            tExport.join();
            failTest("nativeRelease blocked behind global hdrPairsMutex during sony2fuji_hdr_export_jpeg");
        }
        std::this_thread::yield();
    }
    tRelease.join();

    int relCountDuring = -1;
    {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        relCountDuring = gHdrPairReleaseCount;
    }
    require(relCountDuring == 0, "sony2fuji_hdr_release_pair ran while nativeExportJpeg was still active!");

    Java_com_rawlab_android_engine_NativeHDRBridge_nativeMetadata(envMain.ptr(), nullptr, exportPair);
    auto metaEx = consumeException();
    require(metaEx.active && metaEx.message == "HDR pair is closed", "Released pair must reject new callers immediately");

    {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        gReleaseHdrExport = true;
        gCoreCv.notify_all();
    }
    tExport.join();
    require(!exportEx.active, "In-flight HDR export must complete cleanly after concurrent nativeRelease");
    int relCountAfter = -1;
    {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        relCountAfter = gHdrPairReleaseCount;
    }
    require(relCountAfter == 1, "Deferred sony2fuji_hdr_release_pair must execute when export finishes");

    Java_com_rawlab_android_engine_NativeHDRBridge_nativeRelease(envMain.ptr(), nullptr, p1);
    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(envMain.ptr(), nullptr, s1);
    std::cout << "PASS: testHdrPairReleaseDuringExportConcurrency" << std::endl;
}

void testNativePng16DecodeRelease() {
    clearJniRegistries();
    LocalEnv env;
    char path[] = "/tmp/rawlab-jni-png16.XXXXXX";
    const int fd = mkstemp(path);
    require(fd >= 0, "Create PNG16 JNI fixture");
    auto* file = fdopen(fd, "wb");
    require(file != nullptr, "Open PNG16 JNI fixture");
    std::unique_ptr<FILE, decltype(&std::fclose)> output(file, std::fclose);
    std::unique_ptr<spng_ctx, decltype(&spng_ctx_free)> encoder(spng_ctx_new(SPNG_CTX_ENCODER), spng_ctx_free);
    require(encoder != nullptr, "Create PNG16 fixture encoder");
    spng_ihdr header{};
    header.width = 2; header.height = 1;
    header.bit_depth = 16; header.color_type = SPNG_COLOR_TYPE_TRUECOLOR;
    const uint16_t rgb[] = {0x1234, 0x5678, 0x7a01, 0x2345, 0x6789, 0x8b02};
    require(spng_set_png_file(encoder.get(), file) == 0 &&
            spng_set_ihdr(encoder.get(), &header) == 0 &&
            spng_encode_image(encoder.get(), rgb, sizeof(rgb), SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE) == 0,
            "Encode PNG16 JNI fixture");
    output.reset();
    auto buffer = Java_com_rawlab_android_raster_NativePng16_nativeDecode(
        env.ptr(), nullptr, makeJString(path), 2, 1, 2);
    std::remove(path);
    const auto ex = consumeException();
    require(buffer != nullptr && !ex.active, "nativeDecode must return owned PNG16 pixels: " + ex.message);
    require(env.ptr()->GetDirectBufferCapacity(buffer) == 16, "PNG16 JNI buffer has RGBA16 capacity");
    const auto* pixels = static_cast<const uint16_t*>(env.ptr()->GetDirectBufferAddress(buffer));
    const bool correct = pixels && pixels[0] == rgb[3] && pixels[1] == rgb[4] && pixels[2] == rgb[5] &&
        pixels[3] == 65535 && pixels[4] == rgb[0] && pixels[5] == rgb[1] && pixels[6] == rgb[2] && pixels[7] == 65535;
    Java_com_rawlab_android_raster_NativePng16_nativeRelease(env.ptr(), nullptr, buffer);
    require(correct && !env.ptr()->ExceptionCheck(), "Decode/release preserves native-endian pixels and orientation");
    std::cout << "PASS: testNativePng16DecodeRelease" << std::endl;
}

void testNativePng16LutColorConversion() {
    clearJniRegistries();
    LocalEnv env;

    cmsHPROFILE src = cmsCreateProfilePlaceholder(nullptr);
    cmsSetProfileVersion(src, 2.4);
    cmsSetDeviceClass(src, cmsSigDisplayClass);
    cmsSetColorSpace(src, cmsSigRgbData);
    cmsSetPCS(src, cmsSigXYZData);
    cmsCIEXYZ d50 = *cmsD50_XYZ();
    cmsWriteTag(src, cmsSigMediaWhitePointTag, &d50);
    cmsPipeline* pipe = cmsPipelineAlloc(nullptr, 3, 3);
    cmsToneCurve* linear = cmsBuildGamma(nullptr, 1.0);
    cmsToneCurve* curves[3] = {linear, linear, linear};
    cmsUInt16Number clut[2 * 2 * 2 * 3]{};
    size_t idx = 0;
    for (int r = 0; r < 2; ++r)
        for (int g = 0; g < 2; ++g)
            for (int b = 0; b < 2; ++b) {
                cmsCIEXYZ xyz{0.515102 * r + 0.291965 * g + 0.157153 * b,
                              0.241182 * r + 0.692237 * g + 0.066582 * b,
                              std::max(0.0, -0.001049 * r + 0.041882 * g + 0.784378 * b)};
                cmsFloat2XYZEncoded(&clut[idx], &xyz);
                idx += 3;
            }
    cmsPipelineInsertStage(pipe, cmsAT_END, cmsStageAllocToneCurves(nullptr, 3, curves));
    cmsPipelineInsertStage(pipe, cmsAT_END, cmsStageAllocCLut16bit(nullptr, 2, 3, 3, clut));
    cmsPipelineInsertStage(pipe, cmsAT_END, cmsStageAllocToneCurves(nullptr, 3, curves));
    cmsFreeToneCurve(linear);
    cmsWriteTag(src, cmsSigAToB0Tag, pipe);
    cmsPipelineFree(pipe);
    cmsUInt32Number iccLen = 0;
    require(cmsSaveProfileToMem(src, nullptr, &iccLen) != 0 && iccLen > 128, "Serialize A2B0 LUT ICC");
    std::vector<uint8_t> icc(iccLen);
    require(cmsSaveProfileToMem(src, icc.data(), &iccLen) != 0, "Write A2B0 LUT ICC bytes");
    cmsCloseProfile(src);

    jbyteArray jIcc = mockNewByteArray(env.ptr(), static_cast<jsize>(icc.size()));
    mockSetByteArrayRegion(env.ptr(), jIcc, 0, static_cast<jsize>(icc.size()), reinterpret_cast<const jbyte*>(icc.data()));

    std::array<uint16_t, 8> pixels = {32768, 16384, 8192, 65535, 0, 0, 0, 65535};
    jobject directBuf = mockNewDirectByteBuffer(env.ptr(), pixels.data(), sizeof(pixels));
    Java_com_rawlab_android_raster_NativePng16_nativeConvert(env.ptr(), nullptr, directBuf, jIcc);
    auto ex = consumeException();
    require(!ex.active, "Valid A2B0 LUT ICC profile must convert without JNI exception: " + ex.message);
    require(pixels[0] > 32768 && pixels[3] == 65535 && pixels[4] == 0 && pixels[7] == 65535,
        "A2B0 LUT conversion must map wide-gamut red and preserve alpha/black");

    jobject badBuf = mockNewDirectByteBuffer(env.ptr(), pixels.data(), 6);
    Java_com_rawlab_android_raster_NativePng16_nativeConvert(env.ptr(), nullptr, badBuf, jIcc);
    ex = consumeException();
    require(ex.active && ex.className == "java/io/IOException", "Unaligned buffer capacity must throw IOException");

    jbyteArray badIcc = mockNewByteArray(env.ptr(), 32);
    Java_com_rawlab_android_raster_NativePng16_nativeConvert(env.ptr(), nullptr, directBuf, badIcc);
    ex = consumeException();
    require(ex.active && ex.className == "java/io/IOException", "Malformed ICC profile must throw IOException");
    std::cout << "PASS: testNativePng16LutColorConversion" << std::endl;
}

void testCachedJniFieldAndClassLookups() {
    resetMocks();
    LocalEnv env;
    const jlong s = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(env.ptr(), nullptr, 0);
    const jlong p = Java_com_rawlab_android_engine_NativeHDRBridge_nativeDecode(env.ptr(), nullptr, 0, makeJString("hdr.jpg"), 0, -1, nullptr);
    require(s > 0 && p > 0 && !consumeException().active, "Setup failed");

    jobject frame1 = callNativeProcess(env.ptr(), s, "warm.dng", 64, -1);
    require(frame1 != nullptr && !consumeException().active, "Warmup nativeProcess failed");

    const int findBefore = gFindClassCalls.load(std::memory_order_relaxed);
    const int fieldBefore = gGetFieldIdCalls.load(std::memory_order_relaxed);
    const int methodBefore = gGetMethodIdCalls.load(std::memory_order_relaxed);
    const int staticMethodBefore = gGetStaticMethodIdCalls.load(std::memory_order_relaxed);
    require(findBefore > 0 && methodBefore > 0 && staticMethodBefore > 0, "JniCache must initialize on first use");
    require(fieldBefore == 0, "Constructor-based DTO marshalling must perform ZERO GetFieldID calls");

    const std::string hdrJson = R"({"processing":{"family":"rawlab_hdr","version":9}})";
    jobject frame2 = callNativeProcess(env.ptr(), s, "second.dng", 64, -1);
    require(frame2 != nullptr && !consumeException().active, "Second nativeProcess failed");

    jintArray geomOut = Java_com_rawlab_android_engine_NativeHDRBridge_nativeGeometry(
        env.ptr(), nullptr, 400, 300, makeJString(hdrJson));
    require(geomOut != nullptr && !consumeException().active, "nativeGeometry failed");

    jlong rendered = Java_com_rawlab_android_engine_NativeHDRBridge_nativeRender(
        env.ptr(), nullptr, s, p, makeJString(hdrJson), 256, -1, nullptr);
    require(rendered > 0 && !consumeException().active, "nativeRender failed");

    jobject hslOut = Java_com_rawlab_android_engine_NativeHDRBridge_nativeSampleHsl(
        env.ptr(), nullptr, s, p, makeJString(hdrJson), 256, 1, 2, 0.5f, 0.5f, -1);
    require(hslOut != nullptr && !consumeException().active, "nativeSampleHsl failed");

    jbyteArray fp = makeJByteArray(std::vector<jbyte>(32, 7));
    Java_com_rawlab_android_engine_NativeHDRBridge_nativeExportProRAW(
        env.ptr(), nullptr, s, makeJString("in.dng"), makeJString(hdrJson), 0, JNI_TRUE, fp,
        makeJString("/tmp"), makeJString("/tmp/out.jpg"), -1, nullptr, 0, 95);
    require(!consumeException().active, "nativeExportProRAW failed");

    Java_com_rawlab_android_engine_NativeHDRBridge_nativeExportRasterStream(
        env.ptr(), nullptr, s, makeJString("in.jpg"), makeJString(hdrJson), 0, JNI_TRUE, fp,
        makeJString("/tmp"), makeJString("/tmp/out-raster.jpg"), -1, nullptr, 0, 95);
    require(!consumeException().active, "nativeExportRasterStream failed");

    require(gFindClassCalls.load(std::memory_order_relaxed) == findBefore,
        "Cached jclass refs must eliminate repeat FindClass calls");
    require(gGetFieldIdCalls.load(std::memory_order_relaxed) == 0,
        "Zero GetFieldID calls must occur");
    require(gGetMethodIdCalls.load(std::memory_order_relaxed) == methodBefore,
        "Cached jmethodIDs must eliminate repeat GetMethodID calls");
    require(gGetStaticMethodIdCalls.load(std::memory_order_relaxed) == staticMethodBefore,
        "Cached static jmethodIDs must eliminate repeat GetStaticMethodID calls");

    Java_com_rawlab_android_engine_NativeHDRBridge_nativeRelease(env.ptr(), nullptr, rendered);
    Java_com_rawlab_android_engine_NativeHDRBridge_nativeRelease(env.ptr(), nullptr, p);
    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(env.ptr(), nullptr, s);
    std::cout << "PASS: testCachedJniFieldAndClassLookups" << std::endl;
}

void testStructuredProcessMarshalling() {
    resetMocks();
    LocalEnv env;
    const jlong s = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(env.ptr(), nullptr, 0);
    gCapturePayloads = true;

    const std::string editJson = R"({"schema_version":17,"processing":{"family":"rawlab","version":3,"quality":"standard"},"edits":{"exposure":{"mode":"preview","ev":1.75},"look":{"path":"looks/classic.cube","strength":0.75}}})";
    jintArray backendOut = makeJIntArray({-1});

    jobject res = Java_com_rawlab_android_engine_NativeProcessor_nativeProcess(
        env.ptr(), nullptr, s,
        makeJString(editJson),
        makeJString("sample/photo.arw"), nullptr, 0, 0, 0,
        makeJString("/tmp/exported.png"), SONY2FUJI_OUTPUT_PNG, 0, 2048,
        JNI_FALSE, JNI_FALSE, nullptr, -1, backendOut);
    auto ex = consumeException();
    require(res == nullptr && !ex.active, "Export nativeProcess must succeed returning null: " + ex.message);
    require(gCapturedInputPath == "sample/photo.arw", "inputPath mismatch");
    require(gCapturedOutputPath == "/tmp/exported.png", "outputPath mismatch");
    require(gCapturedEditStateJson == editJson, "editStateJson must be forwarded verbatim");
    require(gCapturedRenderOptions.output_target == SONY2FUJI_TARGET_FILE &&
            gCapturedRenderOptions.output_format == SONY2FUJI_OUTPUT_PNG &&
            gCapturedRenderOptions.long_edge == 2048 && gCapturedRenderOptions.preview_long_edge == 0 &&
            gCapturedRenderOptions.interactive_preview == 0 && gCapturedRenderOptions.viewport_preview == 0,
        "Render options mismatch");
    require(asFake(backendOut)->ints[0] == SONY2FUJI_BACKEND_CPU, "backendOut must be populated");

    jobject mig = Java_com_rawlab_android_engine_NativeProcessor_nativeMigrateProcessing(
        env.ptr(), nullptr, s, makeJString(editJson), makeJString("sample/photo.arw"), nullptr, 0, 0, 0, -1);
    ex = consumeException();
    require(mig != nullptr && !ex.active, "nativeMigrateProcessing must succeed: " + ex.message);
    require(asFake(mig)->fields["sourceVersion"].i == 2 &&
            asFake(mig)->fields["targetVersion"].i == 3 &&
            asFake(mig)->fields["disposition"].i == 1 &&
            asFake(mig)->fields["evaluationCount"].i == 20 &&
            asFake(mig)->fields["exposureEv"].f == 0.75f &&
            asFake(mig)->fields["contrast"].f == 1.1f,
        "NativeMigrationResult DTO field mismatch");

    Java_com_rawlab_android_engine_NativeProcessor_nativeProcess(
        env.ptr(), nullptr, s, nullptr, makeJString("sample/photo.arw"),
        nullptr, 0, 0, 0, nullptr, 0, 512, 0, JNI_FALSE, JNI_TRUE, nullptr, -1, nullptr);
    ex = consumeException();
    require(ex.active && ex.className == "java/lang/IllegalArgumentException",
        "Null editStateJson must throw IllegalArgumentException");

    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(env.ptr(), nullptr, s);
    std::cout << "PASS: testStructuredProcessMarshalling" << std::endl;
}

void testStructuredHdrMarshalling() {
    resetMocks();
    LocalEnv env;
    const jlong s = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(env.ptr(), nullptr, 0);
    const jlong p = Java_com_rawlab_android_engine_NativeHDRBridge_nativeDecode(env.ptr(), nullptr, 0, makeJString("hdr.jpg"), 0, -1, nullptr);
    gCapturePayloads = true;

    const std::string hdrJson = R"({"schema_version":16,"processing":{"family":"rawlab_hdr","version":9,"quality":"standard"},"edits":{"exposure":{"ev":1.25},"geometry":{"quarter_turns":1}}})";
    jintArray geomRes = Java_com_rawlab_android_engine_NativeHDRBridge_nativeGeometry(env.ptr(), nullptr, 1000, 800, makeJString(hdrJson));
    require(geomRes != nullptr && !consumeException().active, "nativeGeometry failed");
    require(gCapturedHdrGeometryJson == hdrJson, "HDR geometry JSON marshalling mismatch");

    const jlong outPair = Java_com_rawlab_android_engine_NativeHDRBridge_nativeRender(
        env.ptr(), nullptr, s, p, makeJString(hdrJson), 1024, -1, nullptr);
    auto ex = consumeException();
    require(outPair > 0 && !ex.active, "HDR JSON render failed: " + ex.message);
    require(gCapturedHdrRenderOptions.long_edge == 1024, "HDR render options long_edge mismatch");
    require(gCapturedHdrEditStateJson == hdrJson, "HDR render editStateJson mismatch");

    auto* sdrBmpObj = reinterpret_cast<FakeJObject*>(allocObj(FakeObjKind::Bitmap));
    sdrBmpObj->bitmapWidth = 2;
    sdrBmpObj->bitmapHeight = 2;
    sdrBmpObj->bitmapStride = 8;
    sdrBmpObj->bitmapPixels.assign(16, 0);
    jobject sdrBitmap = reinterpret_cast<jobject>(sdrBmpObj);
    Java_com_rawlab_android_engine_NativeHDRBridge_nativeSdrBitmap(env.ptr(), nullptr, outPair, sdrBitmap);
    ex = consumeException();
    require(!ex.active, "nativeSdrBitmap finite encode failed: " + ex.message);
    require(asFake(sdrBitmap)->bitmapPixels[0] == 128 && asFake(sdrBitmap)->bitmapPixels[3] == 255,
        "sony2fuji_hdr_encode_rgba8_into encoded pixels mismatch");

    gInjectNonFiniteSdr = true;
    const jlong badPair = Java_com_rawlab_android_engine_NativeHDRBridge_nativeRender(
        env.ptr(), nullptr, s, p, makeJString(hdrJson), 1024, -1, nullptr);
    gInjectNonFiniteSdr = false;
    require(badPair > 0 && !consumeException().active, "Setup badPair failed");
    Java_com_rawlab_android_engine_NativeHDRBridge_nativeSdrBitmap(env.ptr(), nullptr, badPair, sdrBitmap);
    ex = consumeException();
    require(ex.active && ex.className == "com/rawlab/android/engine/HDRProcessingException" &&
            ex.unsupportedReason == SONY2FUJI_HDR_REASON_NONFINITE,
        "Non-finite SDR buffer must throw HDRProcessingException(NONFINITE)");

    Java_com_rawlab_android_engine_NativeHDRBridge_nativeRelease(env.ptr(), nullptr, badPair);
    Java_com_rawlab_android_engine_NativeHDRBridge_nativeRelease(env.ptr(), nullptr, outPair);
    Java_com_rawlab_android_engine_NativeHDRBridge_nativeRelease(env.ptr(), nullptr, p);
    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(env.ptr(), nullptr, s);
    std::cout << "PASS: testStructuredHdrMarshalling" << std::endl;
}

void testAbiDelegationRecipeWbAndMpf() {
    resetMocks();
    LocalEnv env;
    gMockMpfResult = 2;
    const jint mpf = Java_com_rawlab_android_raster_NativeMpf_nativeInspectSdrJpegMpf(
        env.ptr(), nullptr, makeJString("/tmp/mpf_photo.jpg"));
    require(mpf == 2 && gCapturedMpfPath == "/tmp/mpf_photo.jpg",
        "nativeInspectSdrJpegMpf must delegate directly to sony2fuji_inspect_sdr_jpeg_mpf");

    const jlong s = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(env.ptr(), nullptr, 0);
    gCapturePayloads = true;
    gMockEffectiveWbTemp = 6500.f;
    gMockEffectiveWbTint = 0.f;

    jobject previewFrame = callNativeProcess(env.ptr(), s, "sample/recipe.arw", 64, -1);
    auto ex = consumeException();
    require(previewFrame != nullptr && !ex.active, "Preview nativeProcess must succeed: " + ex.message);
    const auto& frameFields = asFake(previewFrame)->fields;
    require(frameFields.at("rawTemperature").f == 6500.f && frameFields.at("rawTint").f == 0.f,
        "NativeFrame WB must come from sony2fuji_session_get_effective_raw_white_balance");

    jobject lookValid = Java_com_rawlab_android_engine_NativeLookBridge_validate(env.ptr(), nullptr, makeJString("ok.cube"));
    ex = consumeException();
    require(lookValid != nullptr && !ex.active &&
            asFake(lookValid)->fields["format"].i == SONY2FUJI_LOOK_CUBE &&
            asFake(lookValid)->fields["colorState"].i == SONY2FUJI_LUT_LEGACY_DECLARATION,
        "NativeLookValidation DTO mismatch");

    gMockValidateLookStatus = SONY2FUJI_STATUS_UNSUPPORTED;
    gMockLutColorState = SONY2FUJI_LUT_MISSING_COLOR;
    Java_com_rawlab_android_engine_NativeLookBridge_validate(env.ptr(), nullptr, makeJString("missing_color.cube"));
    ex = consumeException();
    require(ex.active && ex.className == "com/rawlab/android/engine/LUTColorContractException" &&
            ex.status == SONY2FUJI_LUT_MISSING_COLOR,
        "Invalid LUT color contract must throw LUTColorContractException with reason");

    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(env.ptr(), nullptr, s);
    std::cout << "PASS: testAbiDelegationRecipeWbAndMpf" << std::endl;
}

void testForceGpuUnsupportedExceptionMarshalling() {
    resetMocks();
    LocalEnv env;
    const jlong s = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(env.ptr(), nullptr, 2);

    gMockProcessStatus = SONY2FUJI_STATUS_UNSUPPORTED;
    gMockUnsupportedReason = SONY2FUJI_UNSUPPORTED_FORCE_GPU;
    callNativeProcess(env.ptr(), s, "force-gpu.dng", 64, -1);
    ThreadJniException ex = consumeException();
    require(ex.active && ex.className == "com/rawlab/android/engine/NativeProcessingException",
        "UNSUPPORTED status must throw NativeProcessingException");
    require(ex.status == SONY2FUJI_STATUS_UNSUPPORTED &&
            ex.unsupportedReason == SONY2FUJI_UNSUPPORTED_FORCE_GPU,
        "Force GPU unsupported failure must marshal SONY2FUJI_UNSUPPORTED_FORCE_GPU");

    gMockUnsupportedReason = SONY2FUJI_UNSUPPORTED_NONE;
    callNativeProcess(env.ptr(), s, "force-gpu.dng", 64, -1);
    ex = consumeException();
    require(ex.active && ex.className == "com/rawlab/android/engine/NativeProcessingException",
        "Generic UNSUPPORTED status must also throw NativeProcessingException");
    require(ex.status == SONY2FUJI_STATUS_UNSUPPORTED &&
            ex.unsupportedReason == SONY2FUJI_UNSUPPORTED_NONE,
        "Generic unsupported failure must preserve SONY2FUJI_UNSUPPORTED_NONE");

    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(env.ptr(), nullptr, s);
    std::cout << "PASS: testForceGpuUnsupportedExceptionMarshalling" << std::endl;
}

void testBitmapBackedPreviewZeroByteArrayAndPaddedStride() {
    resetMocks();
    LocalEnv env;
    const jlong s = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(env.ptr(), nullptr, 0);

    gMockProcessBufferStridePaddingBytes = 12;
    gMockBitmapStridePaddingBytes = 20;
    gMockProcessPixelSeed = 17;
    gNewByteArrayCalls.store(0, std::memory_order_relaxed);
    gAllocateBitmapCalls.store(0, std::memory_order_relaxed);
    gBitmapLockCalls.store(0, std::memory_order_relaxed);
    gBitmapUnlockCalls.store(0, std::memory_order_relaxed);

    jobject frame = callNativeProcess(env.ptr(), s, "padded.dng", 12, -1);
    auto ex = consumeException();
    require(frame != nullptr && !ex.active, "Bitmap-backed nativeProcess must succeed: " + ex.message);
    require(gNewByteArrayCalls.load() == 0,
        "Bitmap-backed preview must allocate ZERO jbyteArrays, got " + std::to_string(gNewByteArrayCalls.load()));
    require(gAllocateBitmapCalls.load() == 1, "nativeProcess must invoke NativeFrame.allocateBitmap");
    require(gBitmapLockCalls.load() == 1 && gBitmapUnlockCalls.load() == 1,
        "nativeProcess must lock and unlock Bitmap pixels symmetrically");

    jobject bmp = asFake(frame)->fields.at("bitmap").l;
    require(bmp != nullptr && asFake(bmp)->kind == FakeObjKind::Bitmap, "NativeFrame must hold backing Bitmap");
    const auto* fakeBmp = asFake(bmp);
    require(fakeBmp->bitmapWidth == 12 && fakeBmp->bitmapHeight == 12, "Bitmap dimensions mismatch");
    require(fakeBmp->bitmapLockCount == 1 && fakeBmp->bitmapUnlockCount == 1, "Per-bitmap lock/unlock mismatch");
    for (uint32_t y = 0; y < 12; ++y) {
        const uint8_t* row = fakeBmp->bitmapPixels.data() + static_cast<size_t>(y) * fakeBmp->bitmapStride;
        for (uint32_t x = 0; x < 12; ++x) {
            const uint8_t r = static_cast<uint8_t>((17 + x + y * 3) & 0xFF);
            const uint8_t g = static_cast<uint8_t>((17 + x * 2 + y) & 0xFF);
            const uint8_t b = static_cast<uint8_t>((17 + x + y * 5) & 0xFF);
            require(row[x * 4 + 0] == r && row[x * 4 + 1] == g && row[x * 4 + 2] == b && row[x * 4 + 3] == 255,
                "Padded-stride pixel mismatch in Bitmap");
        }
    }

    gMockProcessPixelSeed = 41;
    jobject reusedFrame = callNativeProcess(env.ptr(), s, "padded.dng", 12, -1, bmp);
    ex = consumeException();
    require(reusedFrame != nullptr && !ex.active, "Reusable bitmap nativeProcess must succeed");
    require(gNewByteArrayCalls.load() == 0, "Reusable bitmap preview must perform ZERO NewByteArray allocations");
    require(asFake(reusedFrame)->fields.at("bitmap").l == bmp, "Reusable bitmap must be reused in place");
    require(asFake(bmp)->bitmapPixels[0] == 41, "Reusable bitmap must receive updated pixels");

    gCapturePayloads = true;
    gMockProcessPixelSeed = 73;
    const jstring compatJson = makeJString(R"({"processing":{"family":"rawlab","version":3},"edits":{"exposure":{"mode":"scene","ev":0.0},"look":{"path":"look.cube","strength":0.8}}})");
    jobject compatFrame = Java_com_rawlab_android_engine_NativeProcessor_nativeCompatibilityPreview(
        env.ptr(), nullptr, s, compatJson, makeJString("compat.dng"), nullptr, 0, 0, 0, nullptr);
    ex = consumeException();
    require(compatFrame != nullptr && !ex.active, "nativeCompatibilityPreview must succeed: " + ex.message);
    require(gNewByteArrayCalls.load() == 0, "nativeCompatibilityPreview must perform ZERO NewByteArray allocations");
    jobject compatBmp = asFake(compatFrame)->fields.at("bitmap").l;
    require(compatBmp != nullptr && asFake(compatBmp)->kind == FakeObjKind::Bitmap &&
            asFake(compatBmp)->bitmapPixels[0] == 73,
        "nativeCompatibilityPreview must write directly into NativeFrame Bitmap");

    jobject compatCfgFrame = Java_com_rawlab_android_engine_NativeProcessor_nativeCompatibilityPreview(
        env.ptr(), nullptr, s, compatJson, makeJString("compat.dng"), nullptr, 0, 0, 0,
        makeJString(R"({"variant":"reference"})"));
    ex = consumeException();
    require(compatCfgFrame != nullptr && !ex.active &&
            gCapturedCompatConfigJson == R"({"variant":"reference"})",
        "nativeCompatibilityPreview with configuration must forward JSON to sony2fuji_preview_lut_compatibility_json");

    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(env.ptr(), nullptr, s);
    std::cout << "PASS: testBitmapBackedPreviewZeroByteArrayAndPaddedStride" << std::endl;
}

void testBitmapPreviewMidCopyCancellationUnlocksSymmetrically() {
    resetMocks();
    LocalEnv env;
    const jlong s = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(env.ptr(), nullptr, 0);
    const jlong gen = Java_com_rawlab_android_engine_NativeProcessor_nativeCancellationGeneration(env.ptr(), nullptr, s);
    gCancelOnNextBitmapLock = true;
    gCancelSessionIdOnBitmapLock = s;

    jobject frame = callNativeProcess(env.ptr(), s, "cancel-copy.dng", 16, gen);
    auto ex = consumeException();
    require(frame == nullptr && ex.active &&
            ex.className == "com/rawlab/android/engine/NativeProcessingException" &&
            ex.status == SONY2FUJI_STATUS_CANCELLED,
        "Mid-copy cancellation must throw NativeProcessingException(CANCELLED)");
    require(gBitmapLockCalls.load() == 1 && gBitmapUnlockCalls.load() == 1,
        "Mid-copy cancellation must unlock Bitmap pixels via RAII guard");

    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(env.ptr(), nullptr, s);
    std::cout << "PASS: testBitmapPreviewMidCopyCancellationUnlocksSymmetrically" << std::endl;
}

void testNativePlaneDirectCopyAndMetadataInspection() {
    resetMocks();
    LocalEnv env;
    gMockHdrPlaneStridePaddingFloats = 6;
    const jlong p = Java_com_rawlab_android_engine_NativeHDRBridge_nativeDecode(env.ptr(), nullptr, 0, makeJString("hdr.jpg"), 0, -1, nullptr);
    require(p > 0 && !consumeException().active, "Setup HDR pair failed");

    jfloatArray hdrPlane = Java_com_rawlab_android_engine_NativeHDRBridge_nativePlane(env.ptr(), nullptr, p, JNI_TRUE);
    auto ex = consumeException();
    require(hdrPlane != nullptr && !ex.active, "Padded HDR nativePlane must succeed");
    const auto& floats = asFake(hdrPlane)->floats;
    require(floats.size() == 2 * 2 * 3, "Compacted HDR plane float count mismatch");
    require(floats[0] == 1.0f && floats[3] == 1.1f && floats[6] == 1.25f && floats[9] == 1.35f,
        "Padded HDR plane row compaction mismatch");
    Java_com_rawlab_android_engine_NativeHDRBridge_nativeRelease(env.ptr(), nullptr, p);

    const jlong s = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(env.ptr(), nullptr, 0);
    gMockLensAppliedDistortion = true;
    gMockLensAppliedTca = false;
    gMockLensAppliedVignetting = true;
    jobject lens = Java_com_rawlab_android_engine_NativeProcessor_nativeInspectLens(
        env.ptr(), nullptr, s, makeJString(R"({"lens":{"distortion":true}})"), makeJString("raw.arw"));
    ex = consumeException();
    require(lens != nullptr && !ex.active, "nativeInspectLens must return NativeLensInspection");
    require(asFake(lens)->fields["appliedDistortion"].z == JNI_TRUE &&
            asFake(lens)->fields["appliedTca"].z == JNI_FALSE &&
            asFake(lens)->fields["appliedVignetting"].z == JNI_TRUE,
        "nativeInspectLens flags mismatch");

    gCapturePayloads = true;
    jobject wb = Java_com_rawlab_android_engine_NativeProcessor_nativeResolveCameraWhiteBalance(
        env.ptr(), nullptr, s, makeJString("raw.arw"), SONY2FUJI_PROCESSING_BASIC_V3, SONY2FUJI_X3F_NORMAL, SONY2FUJI_EXPOSURE_SCENE);
    ex = consumeException();
    require(wb != nullptr && !ex.active, "nativeResolveCameraWhiteBalance must return NativeCameraWhiteBalance");
    require(asFake(wb)->fields["temperature"].f == 5200.0f && asFake(wb)->fields["tint"].f == 4.0f,
        "nativeResolveCameraWhiteBalance values mismatch");
    require(gCapturedRecipeWbRequest.recipe_active == 1 && gCapturedRecipeWbRequest.recipe_strength == 1.0f,
        "nativeResolveCameraWhiteBalance must engage recipe_active=1 calibration");

    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(env.ptr(), nullptr, s);
    std::cout << "PASS: testNativePlaneDirectCopyAndMetadataInspection" << std::endl;
}

void testHdrSessionProgressCallbackAndScopeCleanup() {
    resetMocks();
    LocalEnv env;
    const jlong s = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(env.ptr(), nullptr, 0);
    require(s > 0 && !consumeException().active, "Failed to create session for HDR progress test");
    jobject listener = makeStruct("com/rawlab/android/engine/HDRProgressListener");

    const jlong p = Java_com_rawlab_android_engine_NativeHDRBridge_nativeDecode(
        env.ptr(), nullptr, s, makeJString("hdr.jpg"), 0, -1, listener);
    require(p > 0 && !consumeException().active, "Session-scoped nativeDecode with progress listener failed");
    {
        std::lock_guard<std::mutex> jniLock(gJniMutex);
        require(gRecordedHdrProgress == std::vector<jint>({0, 1000}),
            "nativeDecode did not emit expected (0, 1000) HDR progress");
        gRecordedHdrProgress.clear();
    }
    {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        for (const auto& [_, st] : gMockSessions) {
            require(!st->progressCb && !st->progressCtx, "ProgressScope leaked progressCb after nativeDecode");
        }
    }

    Java_com_rawlab_android_engine_NativeHDRBridge_nativeExportJpeg(
        env.ptr(), nullptr, p, s, makeJString("src.jpg"), makeJString("out.jpg"), SONY2FUJI_HDR_COLOR_SRGB, -1, listener, 0, 95);
    require(!consumeException().active, "Session-scoped nativeExportJpeg with progress listener failed");
    {
        std::lock_guard<std::mutex> jniLock(gJniMutex);
        require(gRecordedHdrProgress == std::vector<jint>({0, 1000}),
            "nativeExportJpeg did not emit expected (0, 1000) HDR progress");
    }
    {
        std::lock_guard<std::mutex> lock(gCoreMutex);
        for (const auto& [_, st] : gMockSessions) {
            require(!st->progressCb && !st->progressCtx, "ProgressScope leaked progressCb after nativeExportJpeg");
        }
    }

    Java_com_rawlab_android_engine_NativeHDRBridge_nativeRelease(env.ptr(), nullptr, p);
    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(env.ptr(), nullptr, s);
    std::cout << "PASS: testHdrSessionProgressCallbackAndScopeCleanup" << std::endl;
}

void testHdrV9WithoutChannelCurvesInitializesLegacyChannels() {
    resetMocks();
    LocalEnv env;
    const jlong s = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(env.ptr(), nullptr, 0);
    const jlong p = Java_com_rawlab_android_engine_NativeHDRBridge_nativeDecode(env.ptr(), nullptr, 0, makeJString("hdr.jpg"), 0, -1, nullptr);
    gCapturePayloads = true;

    const std::string v9Json = R"({"schema_version":16,"processing":{"family":"rawlab_hdr","version":9,"quality":"standard"},"edits":{"tone":{"curve":{"mode":"legacy","apply_to_luminosity":true}}}})";
    const jlong outPair = Java_com_rawlab_android_engine_NativeHDRBridge_nativeRender(
        env.ptr(), nullptr, s, p, makeJString(v9Json), 1024, -1, nullptr);
    auto ex = consumeException();
    require(outPair > 0 && !ex.active, "v9 HDR JSON render failed: " + ex.message);
    require(gCapturedHdrEditStateJson == v9Json && gCapturedHdrRenderOptions.long_edge == 1024, "v9 HDR JSON payload mismatch");
    Java_com_rawlab_android_engine_NativeHDRBridge_nativeRelease(env.ptr(), nullptr, outPair);

    {
        jdoubleArray paramArr = makeJDoubleArray({10.0, -5.0, 4.0, 20.0, 0.25, 0.50, 0.75});
        const jdouble sampled = Java_com_rawlab_android_engine_ToneCurveSampling_nativeSampleParametricValue(
            env.ptr(), nullptr, paramArr, 0.3);
        ex = consumeException();
        require(!ex.active && sampled == 0.3, "nativeSampleParametricValue mock failed: " + ex.message);
    }

    Java_com_rawlab_android_engine_NativeHDRBridge_nativeRelease(env.ptr(), nullptr, p);
    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(env.ptr(), nullptr, s);
    std::cout << "PASS: testHdrV9WithoutChannelCurvesInitializesLegacyChannels" << std::endl;
}

void testHdrV9GradingV2AndWbProbe() {
    resetMocks();
    gCapturePayloads = true;
    LocalEnv env;
    const jlong s = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(env.ptr(), nullptr, 0);
    const jlong p = Java_com_rawlab_android_engine_NativeHDRBridge_nativeDecode(env.ptr(), nullptr, 0, makeJString("hdr_v9.jpg"), 0, -1, nullptr);
    require(p > 0, "HDR decode for v9 test failed");

    const jlong outPair = Java_com_rawlab_android_engine_NativeHDRBridge_nativeRender(
        env.ptr(), nullptr, s, p, makeJString(R"({"schema_version":16,"processing":{"family":"rawlab_hdr","version":9}})"), 0, -1, nullptr);
    auto ex = consumeException();
    require(outPair > 0 && !ex.active, "v9 HDR render failed: " + ex.message);

    jobject wbProbe = Java_com_rawlab_android_engine_NativeProcessor_nativeSampleWbProbe(
        env.ptr(), nullptr, s,
        makeJString(R"({"schema_version":17,"processing":{"family":"rawlab","version":3}})"),
        makeJString("wb_probe.dng"), nullptr, 0, 0, 0, 1024, 0, 0.5f, 0.5f, 9, -1);
    ex = consumeException();
    require(wbProbe != nullptr && !ex.active, "nativeSampleWbProbe failed: " + ex.message);
    require(gCapturedRenderOptions.intent == SONY2FUJI_INTENT_PREVIEW && gCapturedRenderOptions.preview_long_edge == 1024,
        "WB probe without a display edge must keep the preview edge");
    require(asFake(wbProbe)->fields["availability"].i == static_cast<jint>(SONY2FUJI_WB_PROBE_AVAILABLE) &&
            asFake(wbProbe)->fields["temperature"].f == 5420.0f &&
            asFake(wbProbe)->fields["tint"].f == -12.5f &&
            asFake(wbProbe)->fields["validPixelCount"].i == 81,
        "NativeWbProbeResult DTO mismatch");

    jobject zoomed = Java_com_rawlab_android_engine_NativeProcessor_nativeSampleWbProbe(
        env.ptr(), nullptr, s,
        makeJString(R"({"schema_version":17,"processing":{"family":"rawlab","version":3}})"),
        makeJString("wb_probe.dng"), nullptr, 0, 0, 0, 1024, 6000, 0.5f, 0.5f, 3, -1);
    ex = consumeException();
    require(zoomed != nullptr && !ex.active && gCapturedRenderOptions.preview_long_edge == 6000 &&
            gCapturedRenderOptions.intent == SONY2FUJI_INTENT_PREVIEW,
        "WB probe display edge must override only the probe preview edge: " + ex.message);
    gCapturedRenderOptions = {};
    jobject invalid = Java_com_rawlab_android_engine_NativeProcessor_nativeSampleWbProbe(
        env.ptr(), nullptr, s,
        makeJString(R"({"schema_version":17,"processing":{"family":"rawlab","version":3}})"),
        makeJString("wb_probe.dng"), nullptr, 0, 0, 0, 1024, 70000, 0.5f, 0.5f, 3, -1);
    ex = consumeException();
    require(invalid == nullptr && ex.active && gCapturedRenderOptions.preview_long_edge == 0,
        "WB probe must reject a display edge above 65535");

    Java_com_rawlab_android_engine_NativeHDRBridge_nativeRelease(env.ptr(), nullptr, outPair);
    Java_com_rawlab_android_engine_NativeHDRBridge_nativeRelease(env.ptr(), nullptr, p);
    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(env.ptr(), nullptr, s);
    std::cout << "PASS: testHdrV9GradingV2AndWbProbe" << std::endl;
}

void testNativeProcessRoiClearsViewportRoiForSubsequentProcess() {
    resetMocks();
    LocalEnv env;
    const jlong s = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(env.ptr(), nullptr, 0);
    require(s > 0 && !consumeException().active, "Failed to create session for ROI scope test");

    jobject roiResult = Java_com_rawlab_android_engine_NativeProcessor_nativeProcessRoi(
        env.ptr(), nullptr, s,
        makeJString(R"({"schema_version":17,"processing":{"family":"rawlab","version":3}})"),
        makeJString("photo.arw"), nullptr, 0, 0, 0, 0.25f, 0.25f, 0.50f, 0.50f, 1024, -1);
    auto ex = consumeException();
    require(roiResult != nullptr && !ex.active, "nativeProcessRoi must succeed: " + ex.message);
    require(gLastProcessSawViewportRoi, "nativeProcessRoi must pass viewport_roi to sony2fuji_session_render");
    jobject bounds = asFake(roiResult)->fields["bounds"].l;
    require(bounds != nullptr && asFake(bounds)->fields["x1"].i == 2 && asFake(bounds)->fields["fullWidth"].i == 2,
        "NativeRoiBounds DTO mismatch");

    jobject fullFrame = callNativeProcess(env.ptr(), s, "photo.arw", 512, -1);
    ex = consumeException();
    require(fullFrame != nullptr && !ex.active, "Subsequent nativeProcess must succeed: " + ex.message);
    require(!gLastProcessSawViewportRoi, "Subsequent nativeProcess must have null viewport_roi on render options");

    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(env.ptr(), nullptr, s);
    std::cout << "PASS: testNativeProcessRoiClearsViewportRoiForSubsequentProcess" << std::endl;
}

void testInspectionJniRoundTripAndPaddedBitmapHooks() {
    resetMocks();
    LocalEnv env;

    jfloatArray srcPt = Java_com_rawlab_android_editor_inspection_InspectionNative_nativeOutputNormToSourceNorm(
        env.ptr(), nullptr, 4000, 3000,
        0.1f, 0.2f, 0.6f, 0.5f, 1, JNI_TRUE, JNI_FALSE, 7.5f, 0.35f, -0.25f,
        0.35, 0.6);
    require(srcPt != nullptr && asFake(srcPt)->floats.size() == 2, "nativeOutputNormToSourceNorm succeeds");

    jfloatArray outPt = Java_com_rawlab_android_editor_inspection_InspectionNative_nativeSourceNormToOutputNorm(
        env.ptr(), nullptr, 4000, 3000,
        0.1f, 0.2f, 0.6f, 0.5f, 1, JNI_TRUE, JNI_FALSE, 7.5f, 0.35f, -0.25f,
        static_cast<jdouble>(asFake(srcPt)->floats[0]), static_cast<jdouble>(asFake(srcPt)->floats[1]));
    require(outPt != nullptr && asFake(outPt)->floats.size() == 2, "nativeSourceNormToOutputNorm round-trips");
    require(std::abs(asFake(outPt)->floats[0] - 0.35f) < 1e-4f && std::abs(asFake(outPt)->floats[1] - 0.6f) < 1e-4f,
        "Android JNI geometry round-trip precision");

    jfloatArray croppedOut = Java_com_rawlab_android_editor_inspection_InspectionNative_nativeSourceNormToOutputNorm(
        env.ptr(), nullptr, 4000, 3000,
        0.25f, 0.25f, 0.5f, 0.5f, 0, JNI_FALSE, JNI_FALSE, 0.0f, 0.0f, 0.0f,
        0.1, 0.1);
    require(croppedOut == nullptr, "Out-of-crop source anchor returns null");

    jintArray inferred = Java_com_rawlab_android_editor_inspection_InspectionNative_nativeInferSourceSize(
        env.ptr(), nullptr, 1500, 2400,
        0.1f, 0.2f, 0.6f, 0.5f, 1, JNI_TRUE, JNI_FALSE, 7.5f, 0.35f, -0.25f);
    require(inferred != nullptr && asFake(inferred)->ints.size() == 2 &&
            asFake(inferred)->ints[0] > 0 && asFake(inferred)->ints[1] > 0,
        "nativeInferSourceSize returns positive dimensions");

    jdoubleArray red = Java_com_rawlab_android_editor_inspection_InspectionNative_nativeColorFromRgb(
        env.ptr(), nullptr, 255, 0, 0);
    require(red != nullptr && asFake(red)->doubles.size() == 7, "nativeColorFromRgb returns 7 doubles");
    require(std::abs(asFake(red)->doubles[3]) < 0.01 && std::abs(asFake(red)->doubles[6] - 0.2126) < 1e-4,
        "nativeColorFromRgb HSB & luminance match core");

    jint gray50 = Java_com_rawlab_android_editor_inspection_InspectionNative_nativeOverlayPixel(
        env.ptr(), nullptr, 20, 200, 250, 5);
    require(gray50 == static_cast<jint>(0xff808080u), "nativeOverlayPixel NEUTRAL_GRAY_50");

    const int w = 4;
    const int h = 4;
    const int stride = w * 4 + 8;
    jobject srcBmp = makeFakeBitmap(w, h, 8);
    jobject dstBmp = makeFakeBitmap(w, h, 8);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t off = static_cast<size_t>(y) * stride + x * 4;
            asFake(srcBmp)->bitmapPixels[off + 0] = static_cast<uint8_t>(x < 2 ? 100 : 200);
            asFake(srcBmp)->bitmapPixels[off + 1] = 100;
            asFake(srcBmp)->bitmapPixels[off + 2] = static_cast<uint8_t>(x < 2 ? 100 : 50);
            asFake(srcBmp)->bitmapPixels[off + 3] = 255;
        }
    }

    jdoubleArray straddle = Java_com_rawlab_android_editor_inspection_InspectionNative_nativeSampleBitmapPatch(
        env.ptr(), nullptr, srcBmp, 1.0 / 3.0, 0.5, 1);
    require(straddle != nullptr && asFake(straddle)->doubles.size() == 7, "nativeSampleBitmapPatch succeeds");
    require(static_cast<int>(asFake(straddle)->doubles[0]) == 133, "Android padded-stride 3x3 straddle R == 133");
    require(asFake(srcBmp)->bitmapLockCount == 1 && asFake(srcBmp)->bitmapUnlockCount == 1,
        "nativeSampleBitmapPatch unlocks bitmap symmetrically");

    require(Java_com_rawlab_android_editor_inspection_InspectionNative_nativeRenderOverlay(
                env.ptr(), nullptr, srcBmp, srcBmp, 1) == JNI_FALSE,
        "nativeRenderOverlay rejects aliasing src==dst");
    require(Java_com_rawlab_android_editor_inspection_InspectionNative_nativeRenderOverlay(
                env.ptr(), nullptr, srcBmp, dstBmp, 5) == JNI_TRUE,
        "nativeRenderOverlay succeeds with padded stride");
    require(asFake(srcBmp)->bitmapLockCount == 2 && asFake(srcBmp)->bitmapUnlockCount == 2 &&
            asFake(dstBmp)->bitmapLockCount == 1 && asFake(dstBmp)->bitmapUnlockCount == 1,
        "nativeRenderOverlay unlocks both bitmaps symmetrically");
    require(asFake(dstBmp)->bitmapPixels[0] == 128 && asFake(dstBmp)->bitmapPixels[1] == 128 &&
            asFake(dstBmp)->bitmapPixels[2] == 128 && asFake(dstBmp)->bitmapPixels[3] == 255,
        "nativeRenderOverlay writes gray50 RGBA8 pixels");

    std::cout << "PASS: testInspectionJniRoundTripAndPaddedBitmapHooks" << std::endl;
}

void testFocusPointJniRoundTripAndSessionGuard() {
    resetMocks();
    LocalEnv env;

    gMockFocusPointInfo = {};
    gMockFocusPointInfo.available = 1;
    gMockFocusPointInfo.status = SONY2FUJI_FOCUS_POINT_AVAILABLE;
    gMockFocusPointInfo.source = SONY2FUJI_FOCUS_SOURCE_SONY_FOCUS_LOCATION;
    gMockFocusPointInfo.focus_mode = SONY2FUJI_FOCUS_MODE_AUTO;
    gMockFocusPointInfo.oriented_source_width = 7008;
    gMockFocusPointInfo.oriented_source_height = 4672;
    gMockFocusPointInfo.norm_x = 0.4;
    gMockFocusPointInfo.norm_y = 0.6;
    gMockFocusPointInfo.norm_width = 0.05;
    gMockFocusPointInfo.norm_height = 0.08;
    gMockFocusPointInfo.has_box = 1;
    gMockFocusPointInfo.exif_orientation = 1;
    gMockFocusPointInfo.raw_flip = 0;

    jdoubleArray inspected = Java_com_rawlab_android_editor_inspection_InspectionNative_nativeInspectRawFocusPoint(
        env.ptr(), nullptr, makeJString("/tmp/test.arw"));
    auto ex = consumeException();
    require(inspected != nullptr && !ex.active && asFake(inspected)->doubles.size() == 13,
        "nativeInspectRawFocusPoint returns 13-double array");
    const auto& d = asFake(inspected)->doubles;
    require(d[0] == 1.0 && d[1] == SONY2FUJI_FOCUS_POINT_AVAILABLE &&
            d[2] == SONY2FUJI_FOCUS_SOURCE_SONY_FOCUS_LOCATION && d[3] == SONY2FUJI_FOCUS_MODE_AUTO &&
            d[4] == 7008.0 && d[5] == 4672.0 &&
            std::abs(d[6] - 0.4) < 1e-9 && std::abs(d[7] - 0.6) < 1e-9 &&
            d[10] == 1.0 && d[11] == 1.0 && d[12] == 0.0,
        "nativeInspectRawFocusPoint marshalled all fields");
    require(gCapturedFocusInspectPath == "/tmp/test.arw", "nativeInspectRawFocusPoint forwarded path");

    jdoubleArray emptyInspect = Java_com_rawlab_android_editor_inspection_InspectionNative_nativeInspectRawFocusPoint(
        env.ptr(), nullptr, makeJString(""));
    ex = consumeException();
    require(emptyInspect == nullptr && !ex.active, "Empty path returns null");

    jdoubleArray projIn = Java_com_rawlab_android_editor_inspection_InspectionNative_nativeProjectFocusPoint(
        env.ptr(), nullptr,
        JNI_TRUE, SONY2FUJI_FOCUS_POINT_AVAILABLE, SONY2FUJI_FOCUS_SOURCE_SONY_FOCUS_LOCATION, SONY2FUJI_FOCUS_MODE_AUTO,
        7008, 4672, 0.4, 0.6, 0.05, 0.08, JNI_TRUE, 1, 0,
        0.2f, 0.2f, 0.5f, 0.5f, 0, JNI_FALSE, JNI_FALSE, 0.0f, 0.0f, 0.0f);
    require(projIn != nullptr && asFake(projIn)->doubles.size() == 8, "nativeProjectFocusPoint succeeds");
    const auto& p = asFake(projIn)->doubles;
    require(p[0] == 1.0 && p[1] == 1.0 &&
            std::abs(p[2] - 0.4) < 1e-6 && std::abs(p[3] - 0.8) < 1e-6 &&
            p[6] == 7008.0 && p[7] == 4672.0,
        "nativeProjectFocusPoint mapped crop coordinates");

    jdoubleArray projOut = Java_com_rawlab_android_editor_inspection_InspectionNative_nativeProjectFocusPoint(
        env.ptr(), nullptr,
        JNI_TRUE, SONY2FUJI_FOCUS_POINT_AVAILABLE, SONY2FUJI_FOCUS_SOURCE_SONY_FOCUS_LOCATION, SONY2FUJI_FOCUS_MODE_AUTO,
        7008, 4672, 0.1, 0.1, 0.05, 0.08, JNI_TRUE, 1, 0,
        0.2f, 0.2f, 0.5f, 0.5f, 0, JNI_FALSE, JNI_FALSE, 0.0f, 0.0f, 0.0f);
    require(projOut != nullptr && asFake(projOut)->doubles[0] == 0.0,
        "nativeProjectFocusPoint reports visible=0 when outside crop");

    jdoubleArray sessNull = Java_com_rawlab_android_editor_inspection_InspectionNative_nativeSessionProjectFocusPoint(
        env.ptr(), nullptr, 0L, nullptr,
        JNI_TRUE, SONY2FUJI_FOCUS_POINT_AVAILABLE, SONY2FUJI_FOCUS_SOURCE_SONY_FOCUS_LOCATION, SONY2FUJI_FOCUS_MODE_AUTO,
        7008, 4672, 0.5, 0.5, 0.0, 0.0, JNI_FALSE, 1, 0,
        0.0f, 0.0f, 1.0f, 1.0f, 0, JNI_FALSE, JNI_FALSE, 0.0f, 0.0f, 0.0f);
    ex = consumeException();
    require(sessNull != nullptr && !ex.active && gCapturedFocusProjectSession == nullptr &&
            asFake(sessNull)->doubles[0] == 1.0,
        "nativeSessionProjectFocusPoint handles sessionId=0L");

    const jlong s = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(env.ptr(), nullptr, 0);
    require(s > 0 && !consumeException().active, "Create session for focus point projection");
    jdoubleArray sessActive = Java_com_rawlab_android_editor_inspection_InspectionNative_nativeSessionProjectFocusPoint(
        env.ptr(), nullptr, s, makeJString("/tmp/test.arw"),
        JNI_TRUE, SONY2FUJI_FOCUS_POINT_AVAILABLE, SONY2FUJI_FOCUS_SOURCE_SONY_FOCUS_LOCATION, SONY2FUJI_FOCUS_MODE_AUTO,
        7008, 4672, 0.5, 0.5, 0.0, 0.0, JNI_FALSE, 1, 0,
        0.0f, 0.0f, 1.0f, 1.0f, 0, JNI_FALSE, JNI_FALSE, 0.0f, 0.0f, 0.0f);
    ex = consumeException();
    require(sessActive != nullptr && !ex.active && gCapturedFocusProjectSession != nullptr &&
            gCapturedFocusProjectPath == "/tmp/test.arw",
        "nativeSessionProjectFocusPoint forwards active session and path");

    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(env.ptr(), nullptr, s);
    jdoubleArray sessClosed = Java_com_rawlab_android_editor_inspection_InspectionNative_nativeSessionProjectFocusPoint(
        env.ptr(), nullptr, s, makeJString("/tmp/test.arw"),
        JNI_TRUE, SONY2FUJI_FOCUS_POINT_AVAILABLE, SONY2FUJI_FOCUS_SOURCE_SONY_FOCUS_LOCATION, SONY2FUJI_FOCUS_MODE_AUTO,
        7008, 4672, 0.5, 0.5, 0.0, 0.0, JNI_FALSE, 1, 0,
        0.0f, 0.0f, 1.0f, 1.0f, 0, JNI_FALSE, JNI_FALSE, 0.0f, 0.0f, 0.0f);
    ex = consumeException();
    require(sessClosed == nullptr && ex.active && ex.className == "java/lang/IllegalArgumentException",
        "nativeSessionProjectFocusPoint rejects destroyed session via SessionGuard");

    std::cout << "PASS: testFocusPointJniRoundTripAndSessionGuard" << std::endl;
}

void testViewportJniRoundTripAndSessionGuard() {
    resetMocks();
    LocalEnv env;

    const jlong s = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(env.ptr(), nullptr, 1);
    require(s > 0 && !consumeException().active, "Failed to create session for viewport JNI test");

    gMockFastGpuSupported = 1;
    jboolean ok = Java_com_rawlab_android_engine_NativeProcessor_nativeSupportsFastFullResGpu(
        env.ptr(), nullptr, s, 0, 6000, 4000, 28000000, makeJString("photo.arw"), nullptr);
    auto ex = consumeException();
    require(ok == JNI_TRUE && !ex.active, "nativeSupportsFastFullResGpu succeeds with null editStateJson");
    require(gCapturedFastGpuQuery.version == SONY2FUJI_FAST_GPU_QUERY_V1_VERSION &&
            gCapturedFastGpuQuery.input_width == 6000 && gCapturedFastGpuQuery.input_height == 4000 &&
            gCapturedFastGpuQuery.max_pixels == 28000000 && gCapturedFastGpuInputPath == "photo.arw" &&
            !gCapturedFastGpuEditJsonPresent,
        "nativeSupportsFastFullResGpu forwarded query fields and null JSON");

    gMockFastGpuSupported = 0;
    ok = Java_com_rawlab_android_engine_NativeProcessor_nativeSupportsFastFullResGpu(
        env.ptr(), nullptr, s, 0, 6000, 4000, 12000000, nullptr,
        makeJString(R"({"schema_version":17,"processing":{"family":"rawlab","version":3}})"));
    ex = consumeException();
    require(ok == JNI_FALSE && !ex.active, "nativeSupportsFastFullResGpu returns false when core reports unsupported");
    require(gCapturedFastGpuEditJsonPresent && gCapturedFastGpuEditJson.find("schema_version") != std::string::npos,
        "nativeSupportsFastFullResGpu forwarded explicit editStateJson");

    ok = Java_com_rawlab_android_engine_NativeProcessor_nativeSupportsFastFullResGpu(
        env.ptr(), nullptr, s, 0, -1, 4000, 12000000, nullptr, nullptr);
    ex = consumeException();
    require(ok == JNI_FALSE && ex.active && ex.className == "java/lang/IllegalArgumentException",
        "nativeSupportsFastFullResGpu rejects negative dimensions with IllegalArgumentException");

    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(env.ptr(), nullptr, s);
    ok = Java_com_rawlab_android_engine_NativeProcessor_nativeSupportsFastFullResGpu(
        env.ptr(), nullptr, s, 0, 6000, 4000, 28000000, nullptr, nullptr);
    ex = consumeException();
    require(ok == JNI_FALSE && ex.active && ex.className == "java/lang/IllegalArgumentException",
        "nativeSupportsFastFullResGpu rejects destroyed session via SessionGuard");

    const double baseScale = 1600.0 / 6000.0;
    require(Java_com_rawlab_android_editor_canvas_ViewportNative_nativePyramidLevel(
                env.ptr(), nullptr, baseScale * 1.04, baseScale) == -1,
        "nativePyramidLevel returns -1 below 1.05 * baseScale");
    require(Java_com_rawlab_android_editor_canvas_ViewportNative_nativePyramidLevel(
                env.ptr(), nullptr, 0.45, baseScale) == 1,
        "nativePyramidLevel selects level 1 at 0.45");
    require(Java_com_rawlab_android_editor_canvas_ViewportNative_nativePyramidLevel(
                env.ptr(), nullptr, 1.0, baseScale) == 0,
        "nativePyramidLevel selects level 0 at 1.0");
    require(Java_com_rawlab_android_editor_canvas_ViewportNative_nativePyramidLevel(
                env.ptr(), nullptr, 0.5, 3072.0 / 8064.0) == 0,
        "nativePyramidLevel jumps to level 0 for 48MP 3072px backing");

    jdoubleArray edgeTiles = Java_com_rawlab_android_editor_canvas_ViewportNative_nativePyramidTiles(
        env.ptr(), nullptr, 6000, 4000, 1024, 0, 1.0, baseScale, 0.90, 0.85, 1.0, 1.0);
    require(edgeTiles != nullptr && asFake(edgeTiles)->doubles.size() == 8, "Edge query returns 1 tile (8 doubles)");
    const auto& ed = asFake(edgeTiles)->doubles;
    require(static_cast<int>(ed[0]) == 0 && static_cast<int>(ed[1]) == 5 &&
            static_cast<int>(ed[2]) == 3 && static_cast<int>(ed[3]) == 928,
        "Edge tile (0,5,3) clamps maxOutputLongEdge to 928");

    jdoubleArray visibleOnly = Java_com_rawlab_android_editor_canvas_ViewportNative_nativePyramidTiles(
        env.ptr(), nullptr, 6000, 4000, 1024, 0, 1.0, baseScale, 0.40, 0.35, 0.60, 0.65);
    jdoubleArray withRing = Java_com_rawlab_android_editor_canvas_ViewportNative_nativePyramidTiles(
        env.ptr(), nullptr, 6000, 4000, 1024, 1, 1.0, baseScale, 0.40, 0.35, 0.60, 0.65);
    require(visibleOnly != nullptr && withRing != nullptr, "Center tile queries succeed");
    const size_t visCount = asFake(visibleOnly)->doubles.size() / 8;
    const size_t ringCount = asFake(withRing)->doubles.size() / 8;
    require(visCount > 0 && ringCount > visCount, "Overscan ring adds neighbor tiles strictly after visible tiles");
    for (size_t i = 0; i < asFake(visibleOnly)->doubles.size(); ++i) {
        require(std::abs(asFake(visibleOnly)->doubles[i] - asFake(withRing)->doubles[i]) < 1e-12,
            "Overscan ring preserves visible prefix identically");
    }

    jdoubleArray grid = Java_com_rawlab_android_editor_canvas_ViewportNative_nativePyramidLevel0Grid(
        env.ptr(), nullptr, 6000, 4000, 1024);
    require(grid != nullptr && asFake(grid)->doubles.size() == 24 * 8,
        "Level-0 grid for 6000x4000 @ 1024 produces 6x4=24 tiles");

    require(Java_com_rawlab_android_editor_canvas_ViewportNative_nativeDetailOverlayCovers(
                env.ptr(), nullptr, 1440, 2160, 6000, 4000, 0,
                0.38, 0.23, 0.62, 0.77,
                0.385, 0.235, 0.585, 0.685, 1.0) == JNI_TRUE,
        "nativeDetailOverlayCovers returns true inside overscan with matching density");
    require(Java_com_rawlab_android_editor_canvas_ViewportNative_nativeDetailOverlayCovers(
                env.ptr(), nullptr, 1440, 2160, 6000, 4000, 0,
                0.38, 0.23, 0.62, 0.77,
                0.35, 0.235, 0.55, 0.685, 1.0) == JNI_FALSE,
        "nativeDetailOverlayCovers returns false when panned outside tile");
    require(Java_com_rawlab_android_editor_canvas_ViewportNative_nativeDetailOverlayCovers(
                env.ptr(), nullptr, 1280, 853, 6000, 4000, 1280,
                0.2, 0.2, 0.6, 0.6,
                0.25, 0.25, 0.55, 0.55, 1.0) == JNI_TRUE,
        "nativeDetailOverlayCovers honors capped maxOutputLongEdge");

    std::cout << "PASS: testViewportJniRoundTripAndSessionGuard" << std::endl;
}

void testSharpenMaskPreviewJniRoundTrip() {
    resetMocks();
    LocalEnv env;

    jobject badResult = Java_com_rawlab_android_engine_NativeProcessor_nativeRenderSharpenMaskPreview(
        env.ptr(), nullptr, nullptr, 1.0f, 50.0f, nullptr);
    auto ex = consumeException();
    require(badResult == nullptr && ex.active,
        "nativeRenderSharpenMaskPreview throws exception for null bitmap");

    const int w = 4;
    const int h = 4;
    const int pad = 8;
    const int stride = w * 4 + pad;
    jobject srcBmp = makeFakeBitmap(w, h, pad);
    jobject dstBmp = makeFakeBitmap(w, h, pad);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t off = static_cast<size_t>(y) * stride + x * 4;
            const uint8_t v = x < 2 ? 50 : 240;
            asFake(srcBmp)->bitmapPixels[off + 0] = v;
            asFake(srcBmp)->bitmapPixels[off + 1] = v;
            asFake(srcBmp)->bitmapPixels[off + 2] = v;
            asFake(srcBmp)->bitmapPixels[off + 3] = 255;
        }
    }

    jobject outBmp = Java_com_rawlab_android_engine_NativeProcessor_nativeRenderSharpenMaskPreview(
        env.ptr(), nullptr, srcBmp, 1.2f, 50.0f, dstBmp);
    ex = consumeException();
    require(outBmp == dstBmp && !ex.active,
        "nativeRenderSharpenMaskPreview populates reusable bitmap cleanly");
    require(asFake(srcBmp)->bitmapLockCount == 1 && asFake(srcBmp)->bitmapUnlockCount == 1 &&
            asFake(dstBmp)->bitmapLockCount == 1 && asFake(dstBmp)->bitmapUnlockCount == 1,
        "nativeRenderSharpenMaskPreview unlocks source and destination bitmaps symmetrically");
    require(asFake(dstBmp)->bitmapPixels[0] == 0 && asFake(dstBmp)->bitmapPixels[2 * 4] == 155 &&
            asFake(dstBmp)->bitmapPixels[2 * 4 + 3] == 255,
        "nativeRenderSharpenMaskPreview writes RGBA8 mask output matching stride");

    std::cout << "PASS: testSharpenMaskPreviewJniRoundTrip" << std::endl;
}

void testHdrDisplayDirectBitmapAndRetain() {
    resetMocks();
    LocalEnv env;
    gMockHdrPlaneStridePaddingFloats = 6;
    const jlong p1 = Java_com_rawlab_android_engine_NativeHDRBridge_nativeDecode(
        env.ptr(), nullptr, 0, makeJString("hdr-direct.jpg"), 0, -1, nullptr);
    require(p1 > 0 && !consumeException().active, "Decode HDR pair for direct output");

    const jlong p2 = Java_com_rawlab_android_engine_NativeHDRBridge_nativeRetain(env.ptr(), nullptr, p1);
    auto ex = consumeException();
    require(p2 > 0 && p2 != p1 && !ex.active, "nativeRetain returns distinct handle");

    Java_com_rawlab_android_engine_NativeHDRBridge_nativeRelease(env.ptr(), nullptr, p1);
    require(gHdrPairReleaseCount == 0, "Original nativeRelease does not destroy retained HdrPairOwner");

    jintArray bins = makeJIntArray(std::vector<jint>(SONY2FUJI_HDR_LUMINANCE_BINS, 0));
    jfloatArray peak = makeJFloatArray(std::vector<jfloat>(1, 0.0f));
    const jint above = Java_com_rawlab_android_engine_NativeHDRBridge_nativeAnalyzePairLuminance(
        env.ptr(), nullptr, p2, bins, peak);
    ex = consumeException();
    require(!ex.active && above >= 2 && asFake(peak)->floats[0] > 1.0f,
        "nativeAnalyzePairLuminance computes stats directly on padded pair without FloatArray");

    jobject wrongBmp = makeFakeBitmap(2, 2, 0);
    const jboolean wrongOk = Java_com_rawlab_android_engine_NativeHDRBridge_nativeDisplayPairBitmap(
        env.ptr(), nullptr, p2, 2.0f, 2.0f, 0, wrongBmp, nullptr);
    ex = consumeException();
    require(wrongOk == JNI_FALSE && ex.active && ex.className == "java/lang/IllegalArgumentException" &&
            asFake(wrongBmp)->bitmapLockCount == 0,
        "nativeDisplayPairBitmap rejects non-RGBA_F16 bitmap");

    jobject f16Bmp = makeFakeF16Bitmap(2, 2, 16);
    const jboolean ok = Java_com_rawlab_android_engine_NativeHDRBridge_nativeDisplayPairBitmap(
        env.ptr(), nullptr, p2, 2.0f, 2.0f, 0, f16Bmp, nullptr);
    ex = consumeException();
    require(ok == JNI_TRUE && !ex.active, "nativeDisplayPairBitmap succeeds on padded RGBA_F16 bitmap");
    require(asFake(f16Bmp)->bitmapLockCount == 1 && asFake(f16Bmp)->bitmapUnlockCount == 1,
        "nativeDisplayPairBitmap locks and unlocks bitmap symmetrically");
    const uint32_t f16Stride = asFake(f16Bmp)->bitmapStride;
    const auto* row1 = reinterpret_cast<const uint16_t*>(asFake(f16Bmp)->bitmapPixels.data() + f16Stride);
    require(row1[0] == 125 && row1[3] == 0x3c00u && row1[4] == 135 && row1[7] == 0x3c00u,
        "nativeDisplayPairBitmap writes padded row pixels accurately");
    require(asFake(f16Bmp)->bitmapPixels[16] == 0xAA,
        "nativeDisplayPairBitmap leaves bitmap row padding bytes untouched");

    Java_com_rawlab_android_engine_NativeHDRBridge_nativeRelease(env.ptr(), nullptr, p2);
    require(gHdrPairReleaseCount == 1, "Releasing retained handle destroys HdrPairOwner");

    const int w = 3, h = 40;
    jfloatArray hdrFloats = makeJFloatArray(std::vector<jfloat>(static_cast<size_t>(w) * h * 3, 2.0f));
    jfloatArray sdrFloats = makeJFloatArray(std::vector<jfloat>(static_cast<size_t>(w) * h * 3, 0.5f));
    jobject cancelBmp = makeFakeF16Bitmap(w, h, 8);
    jobject runnable = makeStruct("java/lang/Runnable");
    gCancelRunnableCallsRemaining = 2;
    gRunnableCallCount = 0;
    const jboolean cancelOk = Java_com_rawlab_android_engine_NativeHDRBridge_nativeDisplayFloatBitmap(
        env.ptr(), nullptr, hdrFloats, sdrFloats, w, h, 2.0f, 2.0f, 0, cancelBmp, runnable);
    ex = consumeException();
    require(cancelOk == JNI_FALSE && ex.active &&
            ex.className == "java/lang/IllegalStateException" && ex.message == "cancelled" &&
            gRunnableCallCount == 2 &&
            asFake(cancelBmp)->bitmapLockCount == 1 && asFake(cancelBmp)->bitmapUnlockCount == 1,
        "nativeDisplayFloatBitmap mid-band cancellation stops at band 2, preserves exception, and unlocks bitmap symmetrically");

    const jlong pCancel = Java_com_rawlab_android_engine_NativeHDRBridge_nativeDecode(
        env.ptr(), nullptr, 0, makeJString("hdr-direct.jpg"), 0, -1, nullptr);
    require(pCancel > 0 && !consumeException().active, "Decode HDR pair for cancellation check");
    jobject pairCancelBmp = makeFakeF16Bitmap(2, 2, 0);
    gCancelRunnableCallsRemaining = 1;
    gRunnableCallCount = 0;
    const jboolean pairCancelOk = Java_com_rawlab_android_engine_NativeHDRBridge_nativeDisplayPairBitmap(
        env.ptr(), nullptr, pCancel, 2.0f, 2.0f, 0, pairCancelBmp, runnable);
    ex = consumeException();
    require(pairCancelOk == JNI_FALSE && ex.active &&
            ex.className == "java/lang/IllegalStateException" && ex.message == "cancelled" &&
            gRunnableCallCount == 1 &&
            asFake(pairCancelBmp)->bitmapLockCount == 1 && asFake(pairCancelBmp)->bitmapUnlockCount == 1,
        "nativeDisplayPairBitmap cancellation preserves pending exception across F16BitmapLock unlock");
    Java_com_rawlab_android_engine_NativeHDRBridge_nativeRelease(env.ptr(), nullptr, pCancel);

    jfloatArray overFloats = makeJFloatArray(std::vector<jfloat>(12, 70000.0f));
    jfloatArray sdrSmall = makeJFloatArray(std::vector<jfloat>(12, 0.5f));
    jobject smallBmp = makeFakeF16Bitmap(2, 2, 0);
    const jboolean overOk = Java_com_rawlab_android_engine_NativeHDRBridge_nativeDisplayFloatBitmap(
        env.ptr(), nullptr, overFloats, sdrSmall, 2, 2, 2.0f, 2.0f, 0, smallBmp, nullptr);
    ex = consumeException();
    require(overOk == JNI_FALSE && !ex.active &&
            asFake(smallBmp)->bitmapLockCount == 1 && asFake(smallBmp)->bitmapUnlockCount == 1,
        "nativeDisplayFloatBitmap returns JNI_FALSE cleanly on unrepresentable values");

    jfloatArray nanFloats = makeJFloatArray(std::vector<jfloat>(12, std::numeric_limits<float>::quiet_NaN()));
    const jboolean nanOk = Java_com_rawlab_android_engine_NativeHDRBridge_nativeDisplayFloatBitmap(
        env.ptr(), nullptr, nanFloats, sdrSmall, 2, 2, 2.0f, 2.0f, 0, smallBmp, nullptr);
    ex = consumeException();
    require(nanOk == JNI_FALSE && ex.active && ex.className == "java/lang/IllegalArgumentException" &&
            asFake(smallBmp)->bitmapLockCount == 2 && asFake(smallBmp)->bitmapUnlockCount == 2,
        "nativeDisplayFloatBitmap throws IllegalArgumentException on NaN and unlocks bitmap");

    std::cout << "PASS: testHdrDisplayDirectBitmapAndRetain" << std::endl;
}

void testParamsCommittedJniRoundTrip() {
    LocalEnv env;
    const jlong s = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(env.ptr(), nullptr, 0);
    require(s > 0 && !consumeException().active, "Create SDR session for params committed check");

    Java_com_rawlab_android_engine_NativeProcessor_nativeApplyParamsJson(
        env.ptr(), nullptr, s, makeJString("{\"schema_version\":5}"));
    require(!consumeException().active, "nativeApplyParamsJson succeeded");

    const std::vector<jbyte> goodFrame{'R', 'F', 'B', '1', 1, 0, 1, 0, 0, 0, 0, 0};
    Java_com_rawlab_android_engine_NativeProcessor_nativeApplyParamsBinary(
        env.ptr(), nullptr, s, makeJByteArray(goodFrame));
    require(!consumeException().active, "nativeApplyParamsBinary accepted valid RFB1 header");

    const std::vector<jbyte> badFrame{'B', 'A', 'D', '!', 1, 0, 1, 0, 0, 0, 0, 0};
    Java_com_rawlab_android_engine_NativeProcessor_nativeApplyParamsBinary(
        env.ptr(), nullptr, s, makeJByteArray(badFrame));
    auto ex = consumeException();
    require(ex.active && ex.className == "java/lang/IllegalArgumentException",
        "nativeApplyParamsBinary rejects invalid magic");

    jobject frame = Java_com_rawlab_android_engine_NativeProcessor_nativeProcessCommitted(
        env.ptr(), nullptr, s, makeJString("/tmp/committed.arw"), nullptr, 0, 0, 0, nullptr, 0, 400, 0,
        JNI_FALSE, JNI_FALSE, nullptr, -1L, nullptr, 0, 95);
    ex = consumeException();
    require(frame != nullptr && !ex.active, "nativeProcessCommitted succeeded: " + ex.message);

    jobject hsl = Java_com_rawlab_android_engine_NativeProcessor_nativeSampleHslCommitted(
        env.ptr(), nullptr, s, makeJString("/tmp/committed.arw"), nullptr, 0, 0, 0, 400, JNI_TRUE,
        1L, 1L, 0.5f, 0.5f, -1L);
    ex = consumeException();
    require(hsl != nullptr && !ex.active, "nativeSampleHslCommitted succeeded: " + ex.message);

    jintArray geom = Java_com_rawlab_android_engine_NativeHDRBridge_nativeGeometryCommitted(
        env.ptr(), nullptr, s, 640, 480);
    ex = consumeException();
    require(geom != nullptr && asFake(geom)->ints.size() == 2 && asFake(geom)->ints[0] == 640 &&
            !ex.active, "nativeGeometryCommitted succeeded");

    const jlong srcPair = Java_com_rawlab_android_engine_NativeHDRBridge_nativeDecodeCameraRawCommitted(
        env.ptr(), nullptr, s, makeJString("/tmp/hdr.arw"), 1200, -1L, nullptr);
    ex = consumeException();
    require(srcPair > 0 && !ex.active, "nativeDecodeCameraRawCommitted succeeded: " + ex.message);

    const jlong outPair = Java_com_rawlab_android_engine_NativeHDRBridge_nativeRenderCommitted(
        env.ptr(), nullptr, s, srcPair, 800, -1L, nullptr);
    ex = consumeException();
    require(outPair > 0 && !ex.active, "nativeRenderCommitted succeeded: " + ex.message);

    jobject hdrHsl = Java_com_rawlab_android_engine_NativeHDRBridge_nativeSampleHslCommitted(
        env.ptr(), nullptr, s, srcPair, 800, 1L, 2L, 0.5f, 0.5f, -1L);
    ex = consumeException();
    require(hdrHsl != nullptr && !ex.active, "HDR nativeSampleHslCommitted succeeded: " + ex.message);

    Java_com_rawlab_android_engine_NativeHDRBridge_nativeRelease(env.ptr(), nullptr, outPair);
    Java_com_rawlab_android_engine_NativeHDRBridge_nativeRelease(env.ptr(), nullptr, srcPair);
    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(env.ptr(), nullptr, s);
    std::cout << "PASS: testParamsCommittedJniRoundTrip" << std::endl;
}

void testSdrDisplayHardwareBufferAndConcurrencyJni() {
    LocalEnv env;
    require(Java_com_rawlab_android_engine_NativeProcessor_nativeSupportsHardwareBufferDisplay(env.ptr(), nullptr) == JNI_FALSE,
        "Host non-Android nativeSupportsHardwareBufferDisplay returns false");
    require(Java_com_rawlab_android_engine_NativeProcessor_nativeRecommendedBatchConcurrency(
        env.ptr(), nullptr, SONY2FUJI_EXECUTOR_STAGE_DECODE) == 2,
        "Decode stage recommended concurrency forwarded");
    require(Java_com_rawlab_android_engine_NativeProcessor_nativeRecommendedBatchConcurrency(
        env.ptr(), nullptr, SONY2FUJI_EXECUTOR_STAGE_DEVELOP) == 1,
        "Develop stage recommended concurrency forwarded");

    const jlong s = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(env.ptr(), nullptr, 1);
    jintArray statusArr = env.ptr()->NewIntArray(1);
    const jint initStatus = -1;
    env.ptr()->SetIntArrayRegion(statusArr, 0, 1, &initStatus);

    jobject buf = Java_com_rawlab_android_engine_NativeProcessor_nativeRenderSdrHardwareBuffer(
        env.ptr(), nullptr, s, nullptr, makeJString("/tmp/sdr.arw"), nullptr, 0, 0, 0,
        400, 0, JNI_FALSE, JNI_FALSE, 400, 300, JNI_TRUE, nullptr, nullptr, nullptr, statusArr, -1L);
    auto ex = consumeException();
    require(buf == nullptr && !ex.active, "Host Auto UNSUPPORTED falls back cleanly without throwing");
    require(asFake(statusArr)->ints[0] == SONY2FUJI_STATUS_UNSUPPORTED, "statusOut populated with UNSUPPORTED");

    Java_com_rawlab_android_engine_NativeProcessor_nativeCancelPreview(env.ptr(), nullptr, s);
    buf = Java_com_rawlab_android_engine_NativeProcessor_nativeRenderSdrHardwareBuffer(
        env.ptr(), nullptr, s, nullptr, makeJString("/tmp/sdr.arw"), nullptr, 0, 0, 0,
        400, 0, JNI_FALSE, JNI_FALSE, 400, 300, JNI_FALSE, nullptr, nullptr, nullptr, statusArr, 0L);
    ex = consumeException();
    require(buf == nullptr && ex.active &&
            ex.className == "com/rawlab/android/engine/NativeProcessingException" &&
            ex.status == SONY2FUJI_STATUS_CANCELLED,
        "Stale cancellationGeneration aborts nativeRenderSdrHardwareBuffer with NativeProcessingException(CANCELLED)");

    jobject hdrBuf = Java_com_rawlab_android_engine_NativeHDRBridge_nativeRenderHdrHardwareBuffer(
        env.ptr(), nullptr, 0L, 4.0f, 4.0f, 0, nullptr);
    ex = consumeException();
    require(hdrBuf == nullptr && !ex.active, "Host non-Android nativeRenderHdrHardwareBuffer returns null cleanly");

    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(env.ptr(), nullptr, s);
    std::cout << "PASS: testSdrDisplayHardwareBufferAndConcurrencyJni" << std::endl;
}

void testHdrOomMemoryShortfallMarshalling() {
    resetMocks();
    LocalEnv env;
    constexpr uint64_t kMiB = 1024ull * 1024ull;

    gMockHdrProbeStatus = SONY2FUJI_STATUS_OUT_OF_MEMORY;
    gMockHdrProbeReason = SONY2FUJI_HDR_REASON_OUT_OF_MEMORY;
    gMockHdrProbeField = SONY2FUJI_HDR_FIELD_PATH;
    gMockMemoryShortfallValid = true;
    gMockMemoryShortfallNeeded = 6144ull * kMiB;
    gMockMemoryShortfallAvailable = 3072ull * kMiB;
    gFormatMemoryPairCalls = 0;

    jobject res = Java_com_rawlab_android_engine_NativeHDRBridge_nativeProbe(
        env.ptr(), nullptr, makeJString("/tmp/oom-hdr.jpg"));
    auto ex = consumeException();
    require(res == nullptr && ex.active &&
            ex.className == "com/rawlab/android/engine/HDRProcessingException" &&
            ex.status == SONY2FUJI_STATUS_OUT_OF_MEMORY &&
            ex.unsupportedReason == SONY2FUJI_HDR_REASON_OUT_OF_MEMORY &&
            ex.hasMemoryShortfall &&
            ex.neededBytes == static_cast<jlong>(6144ull * kMiB) &&
            ex.availableBytes == static_cast<jlong>(3072ull * kMiB) &&
            ex.neededLabel == "6144 MiB" && ex.availableLabel == "3072 MiB" &&
            gFormatMemoryPairCalls == 1,
        "HDR OOM with shortfall must marshal formatted labels and byte counts via lutools");

    gMockMemoryShortfallValid = false;
    gFormatMemoryPairCalls = 0;
    res = Java_com_rawlab_android_engine_NativeHDRBridge_nativeProbe(
        env.ptr(), nullptr, makeJString("/tmp/oom-hdr-fallback.jpg"));
    ex = consumeException();
    require(res == nullptr && ex.active &&
            ex.className == "com/rawlab/android/engine/HDRProcessingException" &&
            ex.status == SONY2FUJI_STATUS_OUT_OF_MEMORY &&
            ex.unsupportedReason == SONY2FUJI_HDR_REASON_OUT_OF_MEMORY &&
            !ex.hasMemoryShortfall &&
            ex.neededBytes == 0 && ex.availableBytes == 0 &&
            ex.neededLabel.empty() && ex.availableLabel.empty() &&
            gFormatMemoryPairCalls == 0,
        "HDR OOM without shortfall must marshal fallback with empty labels");

    gMockMemoryShortfallValid = true;
    gMockFormatMemoryPairStatus = SONY2FUJI_STATUS_INVALID_ARGUMENT;
    gFormatMemoryPairCalls = 0;
    res = Java_com_rawlab_android_engine_NativeHDRBridge_nativeProbe(
        env.ptr(), nullptr, makeJString("/tmp/oom-hdr-format-fail.jpg"));
    ex = consumeException();
    require(res == nullptr && ex.active &&
            ex.className == "com/rawlab/android/engine/HDRProcessingException" &&
            ex.hasMemoryShortfall &&
            ex.neededBytes == static_cast<jlong>(6144ull * kMiB) &&
            ex.availableBytes == static_cast<jlong>(3072ull * kMiB) &&
            ex.neededLabel.empty() && ex.availableLabel.empty() &&
            gFormatMemoryPairCalls == 1,
        "HDR OOM formatter failure must preserve byte counts with empty labels");

    std::cout << "PASS: testHdrOomMemoryShortfallMarshalling" << std::endl;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_rawlab_android_format_NativeFileDetect_nativeDetectFile(
    JNIEnv* env, jobject, jstring path, jstring hintName, jstring hintMime, jintArray outResult);
extern "C" JNIEXPORT jboolean JNICALL
Java_com_rawlab_android_format_NativeFileDetect_nativeDetectBytes(
    JNIEnv* env, jobject, jbyteArray data, jint length, jstring hintName, jstring hintMime, jintArray outResult);
extern "C" JNIEXPORT jboolean JNICALL
Java_com_rawlab_android_format_NativeFileDetect_nativeDetectFd(
    JNIEnv* env, jobject, jint fd, jstring hintName, jstring hintMime, jintArray outResult);

void testFileDetectJniRoundTrip() {
    LocalEnv localEnv;
    JNIEnv* env = localEnv.ptr();
    const auto tempDir = std::filesystem::temp_directory_path() / "rawlab_jni_file_detect_test";
    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
    std::filesystem::create_directories(tempDir, ec);

    const auto dngPath = tempDir / "10009876";
    {
        const size_t ifdOffset = 100000;
        std::vector<uint8_t> bytes(ifdOffset + 18, 0);
        bytes[0] = 'I'; bytes[1] = 'I'; bytes[2] = 42; bytes[3] = 0;
        bytes[4] = static_cast<uint8_t>(ifdOffset & 0xffu);
        bytes[5] = static_cast<uint8_t>((ifdOffset >> 8) & 0xffu);
        bytes[6] = static_cast<uint8_t>((ifdOffset >> 16) & 0xffu);
        bytes[7] = static_cast<uint8_t>((ifdOffset >> 24) & 0xffu);
        bytes[ifdOffset + 0] = 1; bytes[ifdOffset + 1] = 0;
        bytes[ifdOffset + 2] = 0x12; bytes[ifdOffset + 3] = 0xc6;
        bytes[ifdOffset + 4] = 1; bytes[ifdOffset + 5] = 0;
        bytes[ifdOffset + 6] = 4;
        bytes[ifdOffset + 10] = 1; bytes[ifdOffset + 11] = 4;
        std::ofstream out(dngPath, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    {
        jintArray out = env->NewIntArray(2);
        jstring p = env->NewStringUTF(dngPath.u8string().c_str());
        jboolean ok = Java_com_rawlab_android_format_NativeFileDetect_nativeDetectFile(env, nullptr, p, nullptr, nullptr, out);
        require(ok == JNI_TRUE, "nativeDetectFile succeeds on extensionless DNG");
        jint res[2]{};
        env->GetIntArrayRegion(out, 0, 2, res);
        require(res[0] == SONY2FUJI_FILE_KIND_RAW && res[1] == SONY2FUJI_FILE_CONTAINER_DNG,
                "nativeDetectFile classifies extensionless EOF-IFD0 DNG as RAW/DNG");
    }

    const auto jpegAsDngPath = tempDir / "transcoded.DNG";
    {
        const uint8_t jpg[] = {0xff, 0xd8, 0xff, 0xe0, 0, 16, 'J', 'F', 'I', 'F', 0, 1};
        std::ofstream out(jpegAsDngPath, std::ios::binary);
        out.write(reinterpret_cast<const char*>(jpg), sizeof(jpg));
    }
    {
        jintArray out = env->NewIntArray(2);
        jstring p = env->NewStringUTF(jpegAsDngPath.u8string().c_str());
        jstring name = env->NewStringUTF("transcoded.DNG");
        jstring mime = env->NewStringUTF("image/x-adobe-dng");
        jboolean ok = Java_com_rawlab_android_format_NativeFileDetect_nativeDetectFile(env, nullptr, p, name, mime, out);
        require(ok == JNI_TRUE, "nativeDetectFile succeeds on JPEG named .DNG");
        jint res[2]{};
        env->GetIntArrayRegion(out, 0, 2, res);
        require(res[0] == SONY2FUJI_FILE_KIND_RASTER && res[1] == SONY2FUJI_FILE_CONTAINER_JPEG,
                "nativeDetectFile classifies JPEG named .DNG as RASTER/JPEG");
    }

    {
        const uint8_t heif[] = {0, 0, 0, 20, 'f', 't', 'y', 'p', 'm', 's', 'f', '1', 0, 0, 0, 0, 'h', 'e', 'i', 'c'};
        jbyteArray arr = env->NewByteArray(static_cast<jsize>(sizeof(heif)));
        env->SetByteArrayRegion(arr, 0, static_cast<jsize>(sizeof(heif)), reinterpret_cast<const jbyte*>(heif));
        jintArray out = env->NewIntArray(2);
        jboolean ok = Java_com_rawlab_android_format_NativeFileDetect_nativeDetectBytes(
            env, nullptr, arr, static_cast<jint>(sizeof(heif)), nullptr, nullptr, out);
        require(ok == JNI_TRUE, "nativeDetectBytes succeeds on HEIF msf1");
        jint res[2]{};
        env->GetIntArrayRegion(out, 0, 2, res);
        require(res[0] == SONY2FUJI_FILE_KIND_RASTER && res[1] == SONY2FUJI_FILE_CONTAINER_HEIF,
                "nativeDetectBytes classifies HEIF msf1 as RASTER/HEIF");
    }

    {
        const int fd = ::open(dngPath.c_str(), O_RDONLY);
        require(fd >= 0, "open extensionless DNG fd");
        require(::lseek(fd, 7, SEEK_SET) == 7, "seek fd to sentinel offset 7");
        jintArray out = env->NewIntArray(2);
        jstring name = env->NewStringUTF("disguised.tif");
        jstring mime = env->NewStringUTF("image/tiff");
        jboolean ok = Java_com_rawlab_android_format_NativeFileDetect_nativeDetectFd(
            env, nullptr, static_cast<jint>(fd), name, mime, out);
        require(ok == JNI_TRUE, "nativeDetectFd succeeds on EOF-IFD0 DNG");
        jint res[2]{};
        env->GetIntArrayRegion(out, 0, 2, res);
        require(res[0] == SONY2FUJI_FILE_KIND_RAW && res[1] == SONY2FUJI_FILE_CONTAINER_DNG,
                "nativeDetectFd classifies EOF-IFD0 DNG disguised as .tif as RAW/DNG");
        require(::lseek(fd, 0, SEEK_CUR) == 7, "nativeDetectFd preserves caller fd offset via pread");
        ::close(fd);
    }
    {
        const auto cr2Path = tempDir / "canon_no_ext";
        const uint8_t cr2[] = {'I', 'I', 42, 0, 16, 0, 0, 0, 'C', 'R', 2, 0, 0, 0, 0, 0};
        {
            std::ofstream out(cr2Path, std::ios::binary);
            out.write(reinterpret_cast<const char*>(cr2), sizeof(cr2));
        }
        const int fd = ::open(cr2Path.c_str(), O_RDONLY);
        require(fd >= 0, "open extensionless CR2 fd");
        jintArray out = env->NewIntArray(2);
        jboolean ok = Java_com_rawlab_android_format_NativeFileDetect_nativeDetectFd(
            env, nullptr, static_cast<jint>(fd), nullptr, nullptr, out);
        require(ok == JNI_TRUE, "nativeDetectFd succeeds on extensionless CR2");
        jint res[2]{};
        env->GetIntArrayRegion(out, 0, 2, res);
        require(res[0] == SONY2FUJI_FILE_KIND_RAW && res[1] == SONY2FUJI_FILE_CONTAINER_RAW_TIFF,
                "nativeDetectFd classifies extensionless CR2 as RAW/RAW_TIFF");
        ::close(fd);
    }

    std::filesystem::remove_all(tempDir, ec);
    std::cout << "PASS: testFileDetectJniRoundTrip" << std::endl;
}

void testAndroidMemoryHintJniRoundTrip() {
    Java_com_rawlab_android_engine_NativeMemoryHintBridge_nativeClearMemoryHint(nullptr, nullptr);
    require(!sony2fuji::currentAndroidMemoryHint().valid, "clear must reset Android memory hint");

    Java_com_rawlab_android_engine_NativeMemoryHintBridge_nativeSetMemoryHint(
        nullptr, nullptr, 1024LL * 1024 * 1024, 256LL * 1024 * 1024, 6LL * 1024 * 1024 * 1024, JNI_FALSE, 10);
    auto h = sony2fuji::currentAndroidMemoryHint();
    require(h.valid && h.availMemBytes == (1024ULL << 20) && h.thresholdBytes == (256ULL << 20) &&
            h.totalMemBytes == (6ULL << 30) && !h.lowMemory && h.trimLevel == 10,
        "nativeSetMemoryHint must populate sony2fuji::AndroidMemoryHint accurately");

    Java_com_rawlab_android_engine_NativeMemoryHintBridge_nativeSetTrimLevel(nullptr, nullptr, 15);
    h = sony2fuji::currentAndroidMemoryHint();
    require(h.valid && h.trimLevel == 15, "nativeSetTrimLevel must update trimLevel");

    Java_com_rawlab_android_engine_NativeMemoryHintBridge_nativeSetMemoryHint(
        nullptr, nullptr, -100, -50, -1, JNI_TRUE, -5);
    h = sony2fuji::currentAndroidMemoryHint();
    require(h.valid && h.availMemBytes == 0 && h.thresholdBytes == 0 &&
            h.totalMemBytes == 0 && h.lowMemory && h.trimLevel == 0,
        "negative JNI inputs must clamp to 0 safely");

    Java_com_rawlab_android_engine_NativeMemoryHintBridge_nativeClearMemoryHint(nullptr, nullptr);
    require(!sony2fuji::currentAndroidMemoryHint().valid, "final clear must leave hint unset");
    std::cout << "PASS: testAndroidMemoryHintJniRoundTrip" << std::endl;
}

}

void testAutoAdjustJniMarshallingAndCancellation() {
    resetMocks();
    gMockAutoAdjustStatus = SONY2FUJI_STATUS_OK;
    gMockAutoAdjustX3fError.clear();
    gAutoAdjustSawCancelCallback = false;
    LocalEnv env;
    const jlong s = Java_com_rawlab_android_engine_NativeProcessor_nativeCreate(env.ptr(), nullptr, 0);
    const jlong gen = Java_com_rawlab_android_engine_NativeProcessor_nativeCancellationGeneration(env.ptr(), nullptr, s);
    const std::string editJson = R"({"schema_version":29,"processing":{"family":"rawlab","version":5,"quality":"standard"}})";
    jintArray wbOut = env.ptr()->NewIntArray(1);
    jfloatArray res = Java_com_rawlab_android_engine_NativeAutoAdjustBridge_nativeEstimateAutoAdjust(
        env.ptr(), nullptr, s, makeJString(editJson), makeJString("sample/raw.dng"),
        nullptr, 0, 0, 0, SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, wbOut, gen);
    auto ex = consumeException();
    require(res != nullptr && !ex.active, "nativeEstimateAutoAdjust must succeed: " + ex.message);
    require(gAutoAdjustSawCancelCallback, "nativeEstimateAutoAdjust must register CancellationScope callback");
    require(gCapturedAutoAdjustPath == "sample/raw.dng", "auto-adjust inputPath mismatch");
    require(gCapturedAutoAdjustJson == editJson, "auto-adjust editStateJson mismatch");
    require(gCapturedAutoAdjustOptions.intent == SONY2FUJI_INTENT_FINAL &&
            gCapturedAutoAdjustOptions.size_mode == SONY2FUJI_SIZE_NATIVE &&
            gCapturedAutoAdjustOptions.preview_long_edge == 0u,
        "auto-adjust must request full-size final intent");
    require(asFake(wbOut)->ints[0] == static_cast<jint>(SONY2FUJI_AUTO_ADJUST_WB_TEMPERATURE), "wbStatusOut mismatch");
    const auto& vals = asFake(res)->floats;
    require(vals.size() == 11u &&
            std::fabs(vals[0] - 0.65f) < 1e-6f &&
            std::fabs(vals[1] - 5750.0f) < 1e-4f &&
            std::fabs(vals[2] - 9.0f) < 1e-4f &&
            std::fabs(vals[3] - 5200.0f) < 1e-4f &&
            std::fabs(vals[4] - 3.0f) < 1e-4f &&
            std::fabs(vals[5] - 0.12f) < 1e-6f &&
            std::fabs(vals[6] - (-0.35f)) < 1e-6f &&
            std::fabs(vals[7] - 0.25f) < 1e-6f &&
            std::fabs(vals[8] - (-0.08f)) < 1e-6f &&
            std::fabs(vals[9] - 0.11f) < 1e-6f &&
            std::fabs(vals[10] - 0.18f) < 1e-6f,
        "auto-adjust float array order/values mismatch");

    // 取消代数递增后必须抛 CANCELLED（NativeProcessingException status=7）。
    Java_com_rawlab_android_engine_NativeProcessor_nativeCancelPreview(env.ptr(), nullptr, s);
    jfloatArray cancelledRes = Java_com_rawlab_android_engine_NativeAutoAdjustBridge_nativeEstimateAutoAdjust(
        env.ptr(), nullptr, s, makeJString(editJson), makeJString("sample/raw.dng"),
        nullptr, 0, 0, 0, SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, wbOut, gen);
    ex = consumeException();
    require(cancelledRes == nullptr && ex.active &&
            ex.className == "com/rawlab/android/engine/NativeProcessingException",
        "stale cancellation generation must throw NativeProcessingException(CANCELLED)");

    // 不支持（例如画面几乎全黑）无 X3F 详情时抛 NativeProcessingException(UNSUPPORTED)。
    const jlong gen2 = Java_com_rawlab_android_engine_NativeProcessor_nativeCancellationGeneration(env.ptr(), nullptr, s);
    gMockAutoAdjustStatus = SONY2FUJI_STATUS_UNSUPPORTED;
    jfloatArray unsupportedRes = Java_com_rawlab_android_engine_NativeAutoAdjustBridge_nativeEstimateAutoAdjust(
        env.ptr(), nullptr, s, makeJString(editJson), makeJString("sample/black.dng"),
        nullptr, 0, 0, 0, SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, wbOut, gen2);
    ex = consumeException();
    require(unsupportedRes == nullptr && ex.active &&
            ex.className == "com/rawlab/android/engine/NativeProcessingException",
        "UNSUPPORTED without x3f detail must throw NativeProcessingException");

    // 核心给了 X3F 详情时优先保留该详情文本。
    gMockAutoAdjustX3fError = "X3F sensor matrix unsupported";
    jfloatArray x3fErrRes = Java_com_rawlab_android_engine_NativeAutoAdjustBridge_nativeEstimateAutoAdjust(
        env.ptr(), nullptr, s, makeJString(editJson), makeJString("sample/photo.x3f"),
        nullptr, 0, 0, 0, SONY2FUJI_AUTO_ADJUST_SCENE_AUTO, wbOut, gen2);
    ex = consumeException();
    require(x3fErrRes == nullptr && ex.active && ex.message == "X3F sensor matrix unsupported",
        "X3F error detail must be propagated to Java exception");

    gMockAutoAdjustStatus = SONY2FUJI_STATUS_OK;
    gMockAutoAdjustX3fError.clear();
    Java_com_rawlab_android_engine_NativeProcessor_nativeDestroy(env.ptr(), nullptr, s);
    std::cout << "PASS: testAutoAdjustJniMarshallingAndCancellation" << std::endl;
}

int main() {
    struct Case {
        const char* name;
        void (*fn)();
    };
    const Case cases[] = {
        {"testCrossSessionProcessConcurrency", testCrossSessionProcessConcurrency},
        {"testPostRenderHistogramDoesNotBlockOtherSessions", testPostRenderHistogramDoesNotBlockOtherSessions},
        {"testLifecycleDestroyAndSameSessionSerialization", testLifecycleDestroyAndSameSessionSerialization},
        {"testCancellationUnderContention", testCancellationUnderContention},
        {"testHdrCrossSessionRenderConcurrency", testHdrCrossSessionRenderConcurrency},
        {"testHdrPairReleaseDuringExportConcurrency", testHdrPairReleaseDuringExportConcurrency},
        {"testNativePng16DecodeRelease", testNativePng16DecodeRelease},
        {"testNativePng16LutColorConversion", testNativePng16LutColorConversion},
        {"testCachedJniFieldAndClassLookups", testCachedJniFieldAndClassLookups},
        {"testStructuredProcessMarshalling", testStructuredProcessMarshalling},
        {"testStructuredHdrMarshalling", testStructuredHdrMarshalling},
        {"testAbiDelegationRecipeWbAndMpf", testAbiDelegationRecipeWbAndMpf},
        {"testForceGpuUnsupportedExceptionMarshalling", testForceGpuUnsupportedExceptionMarshalling},
        {"testBitmapBackedPreviewZeroByteArrayAndPaddedStride", testBitmapBackedPreviewZeroByteArrayAndPaddedStride},
        {"testBitmapPreviewMidCopyCancellationUnlocksSymmetrically", testBitmapPreviewMidCopyCancellationUnlocksSymmetrically},
        {"testNativePlaneDirectCopyAndMetadataInspection", testNativePlaneDirectCopyAndMetadataInspection},
        {"testHdrSessionProgressCallbackAndScopeCleanup", testHdrSessionProgressCallbackAndScopeCleanup},
        {"testHdrV9WithoutChannelCurvesInitializesLegacyChannels", testHdrV9WithoutChannelCurvesInitializesLegacyChannels},
        {"testHdrV9GradingV2AndWbProbe", testHdrV9GradingV2AndWbProbe},
        {"testNativeProcessRoiClearsViewportRoiForSubsequentProcess", testNativeProcessRoiClearsViewportRoiForSubsequentProcess},
        {"testInspectionJniRoundTripAndPaddedBitmapHooks", testInspectionJniRoundTripAndPaddedBitmapHooks},
        {"testFocusPointJniRoundTripAndSessionGuard", testFocusPointJniRoundTripAndSessionGuard},
        {"testViewportJniRoundTripAndSessionGuard", testViewportJniRoundTripAndSessionGuard},
        {"testSharpenMaskPreviewJniRoundTrip", testSharpenMaskPreviewJniRoundTrip},
        {"testHdrDisplayDirectBitmapAndRetain", testHdrDisplayDirectBitmapAndRetain},
        {"testParamsCommittedJniRoundTrip", testParamsCommittedJniRoundTrip},
        {"testSdrDisplayHardwareBufferAndConcurrencyJni", testSdrDisplayHardwareBufferAndConcurrencyJni},
        {"testHdrOomMemoryShortfallMarshalling", testHdrOomMemoryShortfallMarshalling},
        {"testFileDetectJniRoundTrip", testFileDetectJniRoundTrip},
        {"testAndroidMemoryHintJniRoundTrip", testAndroidMemoryHintJniRoundTrip},
        {"testAutoAdjustJniMarshallingAndCancellation", testAutoAdjustJniMarshallingAndCancellation},
    };
    int failures = 0;
    for (const auto& c : cases) {
        try {
            c.fn();
        } catch (const std::exception& error) {
            unblockAllWaitersForCleanup();
            std::cerr << "FAIL [" << c.name << "]: " << error.what() << std::endl;
            failures++;
        }
    }
    clearJniRegistries();
    if (failures > 0) {
        std::cerr << failures << " JNI session lock test(s) FAILED" << std::endl;
        return 1;
    }
    std::cout << "ALL JNI SESSION LOCK TESTS PASSED" << std::endl;
    return 0;
}
