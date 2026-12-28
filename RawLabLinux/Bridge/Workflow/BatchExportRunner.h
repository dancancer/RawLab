#pragma once

#include "../AiDenoise/AiExportPreparer.h"
#include "sony2fuji_c.h"

#include <QString>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace rawlab {

enum class BatchExportConflictPolicy : int {
    Overwrite = 0,
    UniqueSuffix = 1,
    SkipExisting = 2
};

struct BatchExportItemSpec {
    QString photoPath;
    QString fileName;
    QString outputPath;
    std::string editStateJson;
    bool isRaster = false;
    bool usesAi = false;
    sony2fuji_output_format outputFormat = SONY2FUJI_OUTPUT_JPEG;
    uint32_t jpegQuality = 92u;
    uint32_t longEdge = 0u;
    uint32_t metadataPrivacyFlags = SONY2FUJI_METADATA_PRIVACY_NONE;
    sony2fuji_gpu_mode gpuMode = SONY2FUJI_GPU_AUTO;
    BatchExportConflictPolicy conflictPolicy = BatchExportConflictPolicy::UniqueSuffix;
};

struct BatchExportItemUpdate {
    int index = -1;
    QString status;       // "running" | "succeeded" | "failed" | "skipped" | "cancelled"
    QString outputPath;
    QString message;
    quint64 bytesWritten = 0u;
    std::optional<AiDenoiseState> ai;  // AI 处理进度，或无法使用 AI 的原因；由界面线程翻译
};

class BatchExportRunner {
public:
    using ItemCallback = std::function<void(const BatchExportItemUpdate&)>;
    using FinishedCallback = std::function<void(bool cancelled, int succeeded, int failed, int skipped)>;

    BatchExportRunner();
    ~BatchExportRunner();

    BatchExportRunner(const BatchExportRunner&) = delete;
    BatchExportRunner& operator=(const BatchExportRunner&) = delete;

    bool isRunning() const noexcept { return running_.load(std::memory_order_acquire); }

    bool start(
        std::vector<BatchExportItemSpec> items,
        ItemCallback onItemUpdate,
        FinishedCallback onFinished,
        std::shared_ptr<AiExportPreparer> aiPreparer = {}
    );

    void cancel();
    bool waitForFinished(int timeoutMs = 30000);

    static QString resolveUniqueOutputPath(const QString& desiredPath);

private:
    static int cancelCallback(void* userData) noexcept;
    void runLoop(
        std::vector<BatchExportItemSpec> items,
        ItemCallback onItemUpdate,
        FinishedCallback onFinished,
        std::shared_ptr<AiExportPreparer> aiPreparer
    );

    std::atomic<bool> running_{false};
    std::atomic<bool> cancelRequested_{false};
    std::mutex threadMutex_;
    std::thread workerThread_;
};

}  // namespace rawlab
