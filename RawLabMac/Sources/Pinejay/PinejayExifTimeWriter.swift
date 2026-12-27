import CoreGraphics
import Foundation
import ImageIO

/// 松鸦校正拍摄时间的无损 EXIF 写入器：
/// - 仅当 `taken.source` 不是相机原值（`"camera"`）且 `taken.inferred == false` 时才写；`inferred == true` 一律保持原样。
/// - 绝不写入松鸦推测的地点，GPS 完全保留原图自带并听从“是否带位置”开关。
/// - 使用 `CGImageDestinationCopyImageSource` 无损拷贝图像流，绝不重新压缩画面；
///   实测仅 JPEG（含 HDR JPEG）与 HEIC（含 HDR HEIC）能保持像素/增益图/色彩配置一字不变并正确更新 `DateTimeOriginal`、`DateTimeDigitized` 与时区偏移；
///   TIFF / PNG / DNG 或写后核对不通过时不硬写，返回 `.unsupportedFormat` 由调用方记录“拍摄时间没有校正”。
enum PinejayExifTimeWriter {
    enum Outcome: Equatable, Sendable {
        case notNeeded
        case applied
        case unsupportedFormat
    }

    /// 根据松鸦的 `taken` 字段计算需要写入的 EXIF 当地时间字符串（`YYYY:MM:DD HH:MM:SS`）；不需要校正时返回 `nil`。
    static func correctedExifDateTime(from taken: PinejayPhotoTaken?) -> String? {
        guard let taken,
              taken.inferred == false,
              let rawSource = taken.source?.trimmingCharacters(in: .whitespacesAndNewlines).lowercased(),
              !rawSource.isEmpty,
              rawSource != "camera",
              let rawAt = taken.at?.trimmingCharacters(in: .whitespacesAndNewlines),
              !rawAt.isEmpty else {
            return nil
        }
        return normalizeToExifDateTime(rawAt)
    }

    /// 把松鸦的 `YYYY-MM-DDTHH:MM:SS`、`YYYY-MM-DDTHH:MM` 或 `YYYY-MM-DD` 当地时间规整为 EXIF 格式 `YYYY:MM:DD HH:MM:SS`。
    static func normalizeToExifDateTime(_ raw: String) -> String? {
        let cleaned = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        guard cleaned.count >= 10 else { return nil }
        let datePart = String(cleaned.prefix(10))
        let dParts = datePart.split(separator: "-")
        guard dParts.count == 3,
              let year = Int(dParts[0]), (1000...9999).contains(year),
              let month = Int(dParts[1]), (1...12).contains(month),
              let day = Int(dParts[2]), (1...31).contains(day) else {
            return nil
        }
        var hour = 0, minute = 0, second = 0
        if cleaned.count > 10 {
            let rest = cleaned.dropFirst(10)
            let sep = rest.first
            guard sep == "T" || sep == " " else { return nil }
            let timeRaw = String(rest.dropFirst())
            // 去掉可能的小数秒或意外尾部
            let coreTime = timeRaw.split(whereSeparator: { $0 == "." || $0 == "Z" || $0 == "+" || $0 == "-" }).first.map(String.init) ?? timeRaw
            let tParts = coreTime.split(separator: ":")
            guard tParts.count >= 2,
                  let h = Int(tParts[0]), (0...23).contains(h),
                  let m = Int(tParts[1]), (0...59).contains(m) else {
                return nil
            }
            hour = h
            minute = m
            if tParts.count >= 3, let s = Int(tParts[2]), (0...59).contains(s) {
                second = s
            }
        }
        return String(format: "%04d:%02d:%02d %02d:%02d:%02d", year, month, day, hour, minute, second)
    }

    /// 无损写入校正后的拍摄时间到成片文件；仅支持能通过写后核对的 JPEG / HEIC，其余格式原样保留并返回 `.unsupportedFormat`。
    static func applyCorrectedTakenTime(_ exifDateTime: String, to fileURL: URL) -> Outcome {
        guard let source = CGImageSourceCreateWithURL(fileURL as CFURL, nil),
              let uti = CGImageSourceGetType(source) else {
            return .unsupportedFormat
        }
        let typeID = uti as String
        // 实测验证：macOS ImageIO 下只有 JPEG（含 HDR JPEG）与 HEIC/HEIF（含 HDR HEIC）能通过 CopyImageSource
        // 无损保留压缩图像流、HDR 增益图与 ICC 色彩配置，同时完整更新 DateTimeOriginal/DateTimeDigitized 并清除不匹配的时区偏移。
        guard typeID == "public.jpeg" || typeID == "public.heic" || typeID == "public.heif" else {
            return .unsupportedFormat
        }

        let origProps = CGImageSourceCopyPropertiesAtIndex(source, 0, nil) as? [CFString: Any] ?? [:]
        let origExif = origProps[kCGImagePropertyExifDictionary] as? [CFString: Any] ?? [:]
        let origGPS = origProps[kCGImagePropertyGPSDictionary] as? [CFString: Any]
        let origGainMap = (CGImageSourceCopyAuxiliaryDataInfoAtIndex(source, 0, kCGImageAuxiliaryDataTypeHDRGainMap) as? [CFString: Any])?[kCGImageAuxiliaryDataInfoData] as? Data
        let origICC = iccProfileData(from: source)

        let oldDTO = origExif[kCGImagePropertyExifDateTimeOriginal] as? String
        let oldDTD = origExif[kCGImagePropertyExifDateTimeDigitized] as? String
        let oldOTO = origExif[kCGImagePropertyExifOffsetTimeOriginal] as? String
        let oldOTD = origExif[kCGImagePropertyExifOffsetTimeDigitized] as? String

        let dropOTO = oldOTO != nil && !offsetMatches(newLocalExif: exifDateTime, oldLocalExif: oldDTO, offset: oldOTO!, gps: origGPS)
        let dropOTD = oldOTD != nil && !offsetMatches(newLocalExif: exifDateTime, oldLocalExif: oldDTD, offset: oldOTD!, gps: origGPS)

        let mutableMeta: CGMutableImageMetadata
        if let existing = CGImageSourceCopyMetadataAtIndex(source, 0, nil),
           let copy = CGImageMetadataCreateMutableCopy(existing) {
            mutableMeta = copy
        } else {
            mutableMeta = CGImageMetadataCreateMutable()
        }

        if dropOTO {
            removeExifTag(kCGImagePropertyExifOffsetTimeOriginal, fallbackPath: "exif:OffsetTimeOriginal", in: mutableMeta)
        }
        if dropOTD {
            removeExifTag(kCGImagePropertyExifOffsetTimeDigitized, fallbackPath: "exif:OffsetTimeDigitized", in: mutableMeta)
        }
        CGImageMetadataSetValueMatchingImageProperty(mutableMeta, kCGImagePropertyExifDictionary, kCGImagePropertyExifDateTimeOriginal, exifDateTime as CFString)
        CGImageMetadataSetValueMatchingImageProperty(mutableMeta, kCGImagePropertyExifDictionary, kCGImagePropertyExifDateTimeDigitized, exifDateTime as CFString)

        let outputData = NSMutableData()
        guard let dest = CGImageDestinationCreateWithData(outputData, uti, 1, nil) else {
            return .unsupportedFormat
        }
        let options: [CFString: Any] = [
            kCGImageDestinationMetadata: mutableMeta,
            kCGImageDestinationMergeMetadata: false
        ]
        guard CGImageDestinationCopyImageSource(dest, source, options as CFDictionary, nil) else {
            return .unsupportedFormat
        }

        let written = outputData as Data
        guard verifyWrittenResult(
            written,
            expectedDateTime: exifDateTime,
            expectNoOTO: dropOTO,
            expectNoOTD: dropOTD,
            expectedGainMap: origGainMap,
            expectedICC: origICC
        ) else {
            return .unsupportedFormat
        }

        do {
            try written.write(to: fileURL, options: .atomic)
            return .applied
        } catch {
            return .unsupportedFormat
        }
    }

    // MARK: - 内部核对与时区偏移比对

    private static func removeExifTag(_ propertyKey: CFString, fallbackPath: String, in meta: CGMutableImageMetadata) {
        if let tag = CGImageMetadataCopyTagMatchingImageProperty(meta, kCGImagePropertyExifDictionary, propertyKey),
           let prefix = CGImageMetadataTagCopyPrefix(tag),
           let name = CGImageMetadataTagCopyName(tag) {
            CGImageMetadataRemoveTagWithPath(meta, nil, "\(prefix):\(name)" as CFString)
        }
        CGImageMetadataRemoveTagWithPath(meta, nil, fallbackPath as CFString)
    }

    private static func verifyWrittenResult(
        _ data: Data,
        expectedDateTime: String,
        expectNoOTO: Bool,
        expectNoOTD: Bool,
        expectedGainMap: Data?,
        expectedICC: Data?
    ) -> Bool {
        guard let checkSource = CGImageSourceCreateWithData(data as CFData, nil),
              let props = CGImageSourceCopyPropertiesAtIndex(checkSource, 0, nil) as? [CFString: Any],
              let exif = props[kCGImagePropertyExifDictionary] as? [CFString: Any] else {
            return false
        }
        guard (exif[kCGImagePropertyExifDateTimeOriginal] as? String) == expectedDateTime,
              (exif[kCGImagePropertyExifDateTimeDigitized] as? String) == expectedDateTime else {
            return false
        }
        if expectNoOTO, exif[kCGImagePropertyExifOffsetTimeOriginal] != nil {
            return false
        }
        if expectNoOTD, exif[kCGImagePropertyExifOffsetTimeDigitized] != nil {
            return false
        }
        if let expectedGainMap {
            let actualGain = (CGImageSourceCopyAuxiliaryDataInfoAtIndex(checkSource, 0, kCGImageAuxiliaryDataTypeHDRGainMap) as? [CFString: Any])?[kCGImageAuxiliaryDataInfoData] as? Data
            guard actualGain == expectedGainMap else { return false }
        }
        if let expectedICC {
            let actualICC = iccProfileData(from: checkSource)
            guard actualICC == expectedICC else { return false }
        }
        return true
    }

    private static func iccProfileData(from source: CGImageSource) -> Data? {
        guard let image = CGImageSourceCreateImageAtIndex(source, 0, nil),
              let cs = image.colorSpace else {
            return nil
        }
        return cs.copyICCData() as Data?
    }

    /// 判断原有 EXIF 时区偏移是否还能和校正后的当地时间对得上：
    /// - 拍摄时间本身未变时保留；
    /// - 若文件自带 GPS UTC 时间且“新当地时间 - 旧偏移”与 GPS UTC 吻合（±2 分钟内）也保留；
    /// - 其余情况（时间被修改且无法证明旧偏移仍对应同一时区）一律去掉。
    static func offsetMatches(
        newLocalExif: String,
        oldLocalExif: String?,
        offset: String,
        gps: [CFString: Any]?
    ) -> Bool {
        if let oldLocalExif, oldLocalExif == newLocalExif {
            return true
        }
        guard let newLocalDate = parseExifAsUTCDate(newLocalExif),
              let offsetSeconds = parseOffsetSeconds(offset),
              let gpsUTC = parseGPSUTCDate(gps) else {
            return false
        }
        let candidateUTC = newLocalDate.addingTimeInterval(-Double(offsetSeconds))
        return abs(candidateUTC.timeIntervalSince(gpsUTC)) <= 120
    }

    private static func parseExifAsUTCDate(_ exif: String) -> Date? {
        let formatter = DateFormatter()
        formatter.locale = Locale(identifier: "en_US_POSIX")
        formatter.timeZone = TimeZone(secondsFromGMT: 0)
        formatter.dateFormat = "yyyy:MM:dd HH:mm:ss"
        return formatter.date(from: exif)
    }

    private static func parseOffsetSeconds(_ raw: String) -> Int? {
        let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        if trimmed == "Z" || trimmed == "z" { return 0 }
        guard trimmed.count == 6 else { return nil }
        let sign: Int
        if trimmed.hasPrefix("+") { sign = 1 }
        else if trimmed.hasPrefix("-") { sign = -1 }
        else { return nil }
        let parts = trimmed.dropFirst().split(separator: ":")
        guard parts.count == 2,
              let h = Int(parts[0]), (0...14).contains(h),
              let m = Int(parts[1]), (0...59).contains(m) else {
            return nil
        }
        return sign * (h * 3600 + m * 60)
    }

    private static func parseGPSUTCDate(_ gps: [CFString: Any]?) -> Date? {
        guard let gps,
              let dateStamp = gps[kCGImagePropertyGPSDateStamp] as? String,
              let timeStamp = gps[kCGImagePropertyGPSTimeStamp] as? String else {
            return nil
        }
        let cleanedTime = timeStamp.split(separator: ".").first.map(String.init) ?? timeStamp
        return parseExifAsUTCDate("\(dateStamp) \(cleanedTime)")
    }
}
