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
}
