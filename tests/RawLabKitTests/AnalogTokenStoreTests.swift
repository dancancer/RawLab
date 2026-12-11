import XCTest
@testable import RawLabKit

final class AnalogTokenStoreTests: XCTestCase {
    private final class FakeBackend: AnalogCredentialBackend {
        var saveSucceeds = true
        var stored: String?
        var legacyPlaintext: String?
        var plaintextWrites = 0
        func saveToken(_ token: String) -> Bool {
            guard saveSucceeds else { return false }
            stored = token; return true
        }
        func loadToken() -> String? { stored }
        func deleteToken() { stored = nil }
        func removeLegacyPlaintext() { legacyPlaintext = nil }
    }

    func testFailedSaveRevokesNativeLicenseAndWritesNothing() {
        let backend = FakeBackend(); backend.saveSucceeds = false
        var revoked = 0
        let ok = AnalogTokenStore(backend: backend).persistActivated("secret-token") { revoked += 1 }
        XCTAssertFalse(ok)
        XCTAssertEqual(revoked, 1)
        XCTAssertNil(backend.stored)
        XCTAssertNil(backend.legacyPlaintext)
    }

    func testSuccessfulSaveKeepsNativeLicense() {
        let backend = FakeBackend()
        var revoked = 0
        XCTAssertTrue(AnalogTokenStore(backend: backend).persistActivated("secret-token") { revoked += 1 })
        XCTAssertEqual(revoked, 0)
        XCTAssertEqual(AnalogTokenStore(backend: backend).read(), "secret-token")
    }

    func testReadDeletesLegacyPlaintextAndNeverUsesIt() {
        let backend = FakeBackend(); backend.legacyPlaintext = "old-plain-token"
        XCTAssertNil(AnalogTokenStore(backend: backend).read())
        XCTAssertNil(backend.legacyPlaintext)
    }

    func testClearRemovesEverything() {
        let backend = FakeBackend(); backend.stored = "t"; backend.legacyPlaintext = "p"
        AnalogTokenStore(backend: backend).clear()
        XCTAssertNil(backend.stored); XCTAssertNil(backend.legacyPlaintext)
    }

    func testFailedStatusCarriesReasonWithoutToken() {
        let status = AnalogLicenseStatus.unlicensed.failed(reason: AnalogTokenStore.credentialStoreUnavailableReason)
        XCTAssertFalse(status.licensed)
        XCTAssertEqual(status.reason, "credential_store_unavailable")
    }

    // 凭据库保存失败要单独说明原因，不能落到“格式无效”；Mac 与 iOS 共用这一映射。
    func testActivationFailureMessageFollowsReason() {
        func message(_ reason: String) -> String {
            AnalogLicenseStatus.unlicensed.failed(reason: reason).activationFailureMessageKey
        }
        XCTAssertEqual(message(AnalogTokenStore.credentialStoreUnavailableReason), "无法在本机安全保存授权码，请稍后重试。")
        XCTAssertEqual(message("expired"), "此授权码已过期。")
        XCTAssertEqual(message("version_unsupported"), "此授权码不支持当前主版本。")
        XCTAssertEqual(message("invalid_signature"), "授权码签名校验失败，请检查是否完整复制。")
        XCTAssertEqual(message("invalid_token"), "授权码格式无效，应以 RLA1- 开头。")
    }
}
