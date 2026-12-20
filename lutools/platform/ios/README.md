# `lutools` iOS Framework Reference (`sony2fuji.xcframework`)

iOS 端原生集成、三架构 XCFramework 编译脚本与 C ABI 运行边界参考。
Reference for iOS native integration, multi-slice XCFramework packaging, and C ABI constraints.

- 公共 C ABI：[`lutools/include/sony2fuji/ffi/sony2fuji_c.h`](../../include/sony2fuji/ffi/sony2fuji_c.h)、[`lutools/include/sony2fuji/ffi/sony2fuji_hdr.h`](../../include/sony2fuji/ffi/sony2fuji_hdr.h)
- 构建脚本：[`build-framework.sh`](build-framework.sh)、[`verify-framework.sh`](verify-framework.sh)、[`dng-jxl.sh`](dng-jxl.sh)、[`raw-compatibility.sh`](raw-compatibility.sh)
- 第三方许可声明：[`ThirdPartyNotices.md`](ThirdPartyNotices.md)

---

## 1. 环境要求与目标规格 / Requirements & Targets

| 项目 | 约束 / 规格 |
| :--- | :--- |
| **Deployment Target** | `iOS 18.0` (`IOS_DEPLOYMENT_TARGET`, 默认 `18.0`) |
| **iOS SDK 基线** | Xcode `27.1+`（由 `scripts/ci/check-ios-sdk.sh` 检查） |
| **XCFramework Slices** | `iphoneos-arm64` (`aarch64-apple-ios`), `iphonesimulator-arm64` (`aarch64-apple-ios-sim`), `iphonesimulator-x86_64` (`x86_64-apple-ios`) |
| **核心特性开关** | `-DIOS=ON`、`-DSONY2FUJI_ENABLE_GPU=ON`（Metal）、`-DSONY2FUJI_ENABLE_DNGSDK=ON`、`-DSONY2FUJI_ENABLE_X3F=ON`、`-DSONY2FUJI_ENABLE_LENSFUN=ON`、`-DSONY2FUJI_ENABLE_WAVELET_DENOISE=ON`、`-DSONY2FUJI_ENABLE_CHROMA_DENOISE=ON` |
| **Metal 嵌入检查** | `RAWLAB_RELEASE=1` 时开启 `SONY2FUJI_REQUIRE_EMBEDDED_METAL=ON`，缺少预编译 `.metallib` 直接报错 |

---

## 2. 构建与验证命令 / Build & Verification

```bash
# 构建全量多架构 sony2fuji.xcframework
bash lutools/platform/ios/build-framework.sh

# 发布门禁构建（强制要求嵌入预编译 Metal 库）
RAWLAB_RELEASE=1 bash lutools/platform/ios/build-framework.sh

# 可选：指定本地缓存目录或 DNG SDK 路径
RAWLAB_IOS_SOURCE_CACHE=/path/to/cache \
  bash lutools/platform/ios/build-framework.sh \
  -DFETCHCONTENT_SOURCE_DIR_RAWLAB_DNG_SOURCE=/path/to/dng_sdk_1_7_1

# 产物校验脚本
bash lutools/platform/ios/verify-framework.sh
bash lutools/platform/ios/dng-jxl.sh
bash lutools/platform/ios/raw-compatibility.sh
```

输出产物：`lutools/build-ios/sony2fuji.xcframework`（每个 slice 内附 `Licenses/` 许可文件，含 GPL-3.0、`LICENSE-ALIYUN-RUM-EXCEPTION`、LibRaw 等依赖说明）。

---

## 3. 运行时契约 / Runtime Integration Notes

1. **会话并发与取消**：遵循 [`processing-concurrency.md`](../../docs/processing-concurrency.md) — 单 `sony2fuji_session*` 实例不可并发重入（`SessionLease` 非阻塞返回错误）；Metal 管线与 CPU 池按内存与线程预算受控调度。
2. **处理版本与配方**：SDR 处理版本枚举为 `1..4`（详见 [`processing-version.md`](../../docs/processing-version.md)）；HDR 处理版本为 `1..10`（详见 [`hdr-color-contract.md`](../../docs/hdr-color-contract.md)）。
3. **AI 降噪状态**：`SONY2FUJI_ENABLE_AI_DENOISE` 当前仅在桌面端构建启用（`lutools/cmake/ai-denoise.cmake` 在 `IOS` 下显式禁止构建实验性桌面 AI 包）。
4. **GPU 与内存**：iOS 宿主机在低内存告警与切换照片时清理预览/表面缓存；`SONY2FUJI_GPU_AUTO` 在超出显存/主机内存准入时回退 CPU，`SONY2FUJI_GPU_FORCE` 则显式报错而不伪造成功。
