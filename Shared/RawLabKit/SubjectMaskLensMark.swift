import CryptoKit
import Foundation

/// 畸变校正会移动画面内容，而冻结的蒙版不跟着动，主体边缘可能错开，要提醒用户重新选择。
/// 生成蒙版时的镜头设置记在它的 source 里，跟着蒙版复制、保存和撤销。
public struct SubjectMaskLensMark: Equatable, Sendable {
    private static let prefix = ";lens="

    /// 写在 source 末尾的完整文字。
    let text: String

    /// 镜头设置里影响画面位置的部分。暗角和去紫边不移动画面；没开或用不了畸变校正时，其余几项也不起作用。
    public init(_ lens: LensCorrectionSettings, correctionAvailable: Bool) {
        guard correctionAvailable, lens.distortion else {
            text = Self.prefix + "off"
            return
        }
        // 切回自动匹配后，上次手动选的配置编号还留着但不起作用，所以用核心实际采用的编号。
        let parts = [String(lens.autoCrop), lens.coreProfileID,
                     lens.focalLength.map { "\($0)" } ?? "", lens.cropFactor.map { "\($0)" } ?? ""]
        let digest = SHA256.hash(data: Data(parts.joined(separator: "\n").utf8))
        text = Self.prefix + digest.prefix(4).map { String(format: "%02x", $0) }.joined()
    }

    /// 没有记录的蒙版无从判断，不参与；只要有一个蒙版与当前镜头设置相符就不提醒。
    public func isMisaligned(with stack: LocalMaskStackSettings) -> Bool {
        let made = stack.layers.flatMap(\.components).compactMap { component -> Substring? in
            guard case .raster(let raster) = component.payload, let source = raster.source,
                  let prefix = source.range(of: Self.prefix, options: .backwards) else { return nil }
            // 别的工具也可能写出相似的 source，格式不完全相符的不当作记录。
            let value = source[prefix.upperBound...]
            let isMark = value == "off" || (value.count == 8 && value.allSatisfy { "0123456789abcdef".contains($0) })
            return isMark ? source[prefix.lowerBound...] : nil
        }
        return !made.isEmpty && !made.contains { $0 == text }
    }
}

public extension LocalMaskRaster {
    /// 加上记录后 source 超出长度上限时保持原样：蒙版本身可用，只是以后不再提醒。
    func marked(_ mark: SubjectMaskLensMark) -> LocalMaskRaster {
        LocalMaskRaster(width: width, height: height, data: data, source: (source ?? "") + mark.text, feather: feather, rect: rect) ?? self
    }
}
