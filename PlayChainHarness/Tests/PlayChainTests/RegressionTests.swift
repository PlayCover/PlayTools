import XCTest
import Security
import HarnessCore
import PlayChain

final class RegressionTests: XCTestCase {
    override func setUp() {
        _ = Backend.playChain(freshDatabase: "regression-\(name)")
    }

    private func copy(_ query: [String: Any]) -> OSStatus {
        var out: Unmanaged<CFTypeRef>?
        let status = pc_SecItemCopyMatching(query as CFDictionary, &out)
        out?.release()
        return status
    }

    func testAddWithAccessControl() throws {
        let accc = try XCTUnwrap(SecAccessControlCreateWithFlags(nil, kSecAttrAccessibleWhenUnlocked,
                                                                 .userPresence, nil))
        let item: [String: Any] = [kSecClass as String: kSecClassGenericPassword, kSecAttrAccount as String: "a",
                                   kSecAttrAccessControl as String: accc, kSecValueData as String: Data("pw".utf8)]
        XCTAssertEqual(pc_SecItemAdd(item as CFDictionary, nil), errSecSuccess)
        let query: [String: Any] = [kSecClass as String: kSecClassGenericPassword, kSecAttrAccount as String: "a"]
        let change: [String: Any] = [kSecAttrAccessControl as String: accc]
        XCTAssertEqual(pc_SecItemUpdate(query as CFDictionary, change as CFDictionary), errSecSuccess)
        XCTAssertEqual(copy(query), errSecSuccess)
    }

    func testNonNumericStringDoesNotMatchZero() {
        let item: [String: Any] = [kSecClass as String: kSecClassGenericPassword, kSecAttrAccount as String: "a",
                                   kSecAttrType as String: 0]
        XCTAssertEqual(pc_SecItemAdd(item as CFDictionary, nil), errSecSuccess)
        var query = item
        query[kSecAttrType as String] = "abc"
        XCTAssertEqual(copy(query), errSecItemNotFound)
        query[kSecAttrType as String] = "0"
        XCTAssertEqual(copy(query), errSecSuccess)
    }

    func testPermanentAsNumber() throws {
        let tag = Data("perm-number".utf8)
        let params: [String: Any] = [kSecAttrKeyType as String: kSecAttrKeyTypeECSECPrimeRandom,
                                     kSecAttrKeySizeInBits as String: 256,
                                     kSecAttrIsPermanent as String: NSNumber(value: 1),
                                     kSecAttrApplicationTag as String: tag]
        let key = pc_SecKeyCreateRandomKey(params as CFDictionary, nil)
        XCTAssertNotNil(key)
        XCTAssertEqual(copy([kSecClass as String: kSecClassKey, kSecAttrApplicationTag as String: tag]),
                       errSecSuccess)
    }

    func testAddKeyDataWithoutClass() throws {
        let priv = try XCTUnwrap(SecKeyCreateRandomKey([kSecAttrKeyType: kSecAttrKeyTypeRSA,
                                                        kSecAttrKeySizeInBits: 2048] as CFDictionary, nil))
        let der = try XCTUnwrap(SecKeyCopyExternalRepresentation(try XCTUnwrap(SecKeyCopyPublicKey(priv)), nil))
        let tag = Data("no-kcls".utf8)
        let item: [String: Any] = [kSecClass as String: kSecClassKey, kSecAttrKeyType as String: kSecAttrKeyTypeRSA,
                                   kSecAttrApplicationTag as String: tag, kSecValueData as String: der]
        XCTAssertEqual(pc_SecItemAdd(item as CFDictionary, nil), errSecSuccess)
        XCTAssertEqual(copy([kSecClass as String: kSecClassKey, kSecAttrApplicationTag as String: tag,
                             kSecReturnRef as String: true]), errSecSuccess)
    }

    func testFailedPairLeavesNoPrivateKey() {
        let tag = Data("half-pair".utf8)
        let params: [String: Any] = [
            kSecAttrKeyType as String: kSecAttrKeyTypeECSECPrimeRandom, kSecAttrKeySizeInBits as String: 256,
            kSecAttrIsPermanent as String: true, kSecAttrApplicationTag as String: tag,
            kSecPublicKeyAttrs as String: [kSecMatchLimit as String: 0]  // makes only the public add fail
        ]
        XCTAssertEqual(pc_SecKeyGeneratePair(params as CFDictionary, nil, nil), errSecParam)
        XCTAssertEqual(copy([kSecClass as String: kSecClassKey, kSecAttrApplicationTag as String: tag]),
                       errSecItemNotFound)
    }
}
