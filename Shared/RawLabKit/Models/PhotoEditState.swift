import Foundation

public struct PhotoEditState: Codable, Equatable {
    public var settings: Adjustments
    public var filmID: String?
    public var masterRecipeID: String?
    public var updatedAt: Date

    public init(settings: Adjustments = Adjustments(), filmID: String? = nil, updatedAt: Date = Date(timeIntervalSince1970: 0)) {
        self.settings = settings
        self.filmID = filmID ?? settings.lutID
        self.masterRecipeID = settings.masterRecipeID
        self.updatedAt = updatedAt
    }

    public init(settings: Adjustments = Adjustments(), filmID: String, masterRecipeID: String?) {
        self.settings = settings
        self.filmID = filmID
        self.masterRecipeID = masterRecipeID
        self.updatedAt = Date(timeIntervalSince1970: 0)
    }

    private init(settings: Adjustments, exactFilmID: String?, masterRecipeID: String?, updatedAt: Date) {
        self.settings = settings
        self.filmID = exactFilmID
        self.masterRecipeID = masterRecipeID
        self.updatedAt = updatedAt
    }

    public func replacing(settings: Adjustments, preservingFilmID filmID: String?) -> PhotoEditState {
        PhotoEditState(settings: settings, exactFilmID: filmID, masterRecipeID: settings.masterRecipeID, updatedAt: updatedAt)
    }

    public func hasSameAdjustments(as other: PhotoEditState) -> Bool {
        settings == other.settings && filmID == other.filmID
    }

    public func withUpdatedAt(_ date: Date) -> PhotoEditState {
        .init(settings: settings, exactFilmID: filmID, masterRecipeID: masterRecipeID, updatedAt: date)
    }

    private enum CodingKeys: String, CodingKey {
        case settings, filmID, masterRecipeID, updatedAt
    }

    public init(from decoder: Decoder) throws {
        let values = try decoder.container(keyedBy: CodingKeys.self)
        settings = try Adjustments(from: try values.superDecoder(forKey: .settings), defaultLegacyFlavor: values.contains(.updatedAt) ? .ios : .mac)
        filmID = try values.decodeIfPresent(String.self, forKey: .filmID)
        masterRecipeID = try values.decodeIfPresent(String.self, forKey: .masterRecipeID)
        updatedAt = try values.decodeIfPresent(Date.self, forKey: .updatedAt) ?? Date(timeIntervalSince1970: 0)
    }

    public func encode(to encoder: Encoder) throws {
        var container = encoder.container(keyedBy: CodingKeys.self)
        let isLegacyV1 = (encoder.userInfo[Adjustments.legacyV1EncodingKey] as? Bool) == true
        try container.encode(settings, forKey: .settings)
        if isLegacyV1 {
            try container.encode(filmID ?? "", forKey: .filmID)
            try container.encodeIfPresent(masterRecipeID, forKey: .masterRecipeID)
        } else {
            try container.encodeIfPresent(filmID, forKey: .filmID)
            try container.encodeIfPresent(masterRecipeID, forKey: .masterRecipeID)
            if updatedAt != Date(timeIntervalSince1970: 0) {
                try container.encode(updatedAt, forKey: .updatedAt)
            }
        }
    }
}

public typealias MacPhotoEditState = PhotoEditState

public struct MacPhotoEditSession {
    private var edits: [URL: PhotoEditState] = [:]

    public init() {}

    public mutating func save(_ url: URL, settings: Adjustments, filmID: String, masterRecipeID: String? = nil) {
        edits[url.standardizedFileURL] = PhotoEditState(settings: settings, filmID: filmID, masterRecipeID: masterRecipeID)
    }

    public func state(for url: URL, defaultFilmID: String) -> PhotoEditState {
        edits[url.standardizedFileURL] ?? PhotoEditState(settings: Adjustments(), filmID: defaultFilmID, masterRecipeID: nil)
    }
}
