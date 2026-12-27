import AppKit
import RawLabKit
import SwiftUI

enum PinejayBatchAction: Equatable, Sendable {
    case paste
    case applyCurrentSettings
    case addToCollection
}

struct PinejayBatchPreparationProgress: Equatable, Sendable {
    let action: PinejayBatchAction
    let currentIndex: Int
    let total: Int
    let fileName: String?
    let receivedBytes: Int64
    let totalBytes: Int64

    var fraction: Double {
        guard total > 0 else { return 0 }
        let completedBase = Double(max(0, currentIndex - 1))
        let itemPart: Double
        if currentIndex > 0, totalBytes > 0 {
            itemPart = min(1.0, max(0.0, Double(receivedBytes) / Double(totalBytes)))
        } else {
            itemPart = 0
        }
        return min(1.0, max(0.0, (completedBase + itemPart) / Double(total)))
    }
}

struct PinejayPreparedBatchPhoto: Equatable, Sendable {
    let item: PinejayPhotoItem
    let activePhoto: ActivePinejayPhoto
    let wasAlreadyOpen: Bool
    let shouldFlushOutbox: Bool
}

struct PinejaySkippedBatchPhoto: Equatable, Sendable {
    let photoID: Int
    let displayName: String
    let reason: String
}

struct PinejayBatchPreparationResult: Equatable, Sendable {
    let prepared: [PinejayPreparedBatchPhoto]
    let skipped: [PinejaySkippedBatchPhoto]
    let cancelled: Bool
    let abortReason: String?
}

/// 选片网格底部的批量原图准备进度条（黄色仅用于进度条本身，可随时取消）。
struct PinejayBatchPreparationBar: View {
    let progress: PinejayBatchPreparationProgress
    let onCancel: () -> Void

    var body: some View {
        VStack(spacing: 0) {
            Divider()
            HStack(spacing: 10) {
                VStack(alignment: .leading, spacing: 4) {
                    HStack(spacing: 6) {
                        Text(L10n.format("正在准备原图 %@ / %@", String(max(1, progress.currentIndex)), String(max(1, progress.total))))
                            .font(.system(size: 12, weight: .medium))
                            .monospacedDigit()
                            .fixedSize()
                        if let fileName = progress.fileName, !fileName.isEmpty {
                            Text(fileName)
                                .font(.system(size: 11))
                                .foregroundStyle(.secondary)
                                .lineLimit(1)
                                .truncationMode(.middle)
                        }
                    }
                    PinejayDownloadBar(fraction: progress.currentIndex > 0 ? progress.fraction : nil)
                }
                .frame(maxWidth: .infinity, alignment: .leading)
                Button(L10n.text("取消"), action: onCancel)
                    .controlSize(.small)
                    .accessibilityIdentifier("pinejay.batchPrep.cancel")
            }
            .padding(.horizontal, 12)
            .padding(.vertical, 8)
            .background(Color(nsColor: .windowBackgroundColor))
        }
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("pinejay.batchPrep.bar")
    }
}
