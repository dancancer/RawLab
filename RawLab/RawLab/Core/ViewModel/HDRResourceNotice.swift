import Foundation

struct HDRResourceNotice {
    enum Change: Equatable {
        case keep
        case show(String)
        case clear
    }

    var message: String?

    static func delivered(isHDREditing: Bool, missingMessage: String?) -> HDRResourceNotice {
        isHDREditing ? HDRResourceNotice(message: missingMessage) : HDRResourceNotice()
    }

    var afterUndeliveredFrame: HDRResourceNotice { HDRResourceNotice() }

    mutating func change(to message: String?, status: String?) -> Change {
        guard message != self.message else { return .keep }
        let previous = self.message
        self.message = message
        if let message { return .show(message) }
        return status == previous ? .clear : .keep
    }
}
