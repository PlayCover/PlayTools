import XCTest
import Security
@testable import HarnessCore

final class HarnessTests: XCTestCase {
    func testAllScriptsLoad() throws {
        let scripts = try Script.loadAll()
        XCTAssertGreaterThan(scripts.count, 0)
        XCTAssertEqual(Set(scripts.map(\.name)).count, scripts.count)
    }

    func testNormalizesVolatileValuesAndKeepsShape() throws {
        let klbl = Data([1, 2, 3])
        let attrs: [String: Any] = [
            "class": "genp", "acct": "a", "sync": kCFBooleanFalse!, "bsiz": 256,
            "cdat": Date(), "klbl": klbl, "agrp": "ABCDE12345.com.example", "v_Data": Data("pw".utf8),
            "UUID": "1234"
        ]
        let backend = Backend(
            add: { _ in (errSecSuccess, nil) },
            copyMatching: { query in
                let wantsRef = (query as? [String: Any])?["r_PersistentRef"] != nil
                return (errSecSuccess, wantsRef ? Data([9, 9]) as CFData : [attrs, attrs] as CFArray)
            },
            update: { _, _ in errSecSuccess },
            delete: { _ in errSecItemNotFound },
            createRandomKey: { _ in (errSecParam, nil) },
            generatePair: { _ in (errSecParam, nil, nil) }
        )
        let script = Script(name: "t", steps: [
            .init(operation: "copy", dict: ["class": "genp", "r_Attributes": true, "m_Limit": "m_LimitAll"],
                  save: "x"),
            .init(operation: "copy", dict: ["class": "genp", "acct": "$x.0.acct", "r_PersistentRef": true]),
            .init(operation: "createRandomKey", dict: [:])
        ])
        let data = try Runner(backend: backend).run(script)
        let json = try XCTUnwrap(JSONSerialization.jsonObject(with: data) as? [String: Any])
        let steps = try XCTUnwrap(json["steps"] as? [[String: Any]])
        let rows = try XCTUnwrap(steps[0]["result"] as? [[String: Any]])
        let first = rows[0]
        XCTAssertEqual(first["cdat"] as? [String: String], ["$date": "*"])
        XCTAssertEqual(first["klbl"] as? [String: String], ["$id": "klbl#1"])
        XCTAssertEqual(rows[1]["klbl"] as? [String: String], ["$id": "klbl#1"])
        XCTAssertEqual(first["agrp"] as? String, "TEAMID.com.example")
        XCTAssertEqual(first["v_Data"] as? [String: String], ["$data": "7077"])
        XCTAssertEqual(first["UUID"] as? [String: String], ["$uuid": "*"])
        XCTAssertEqual(steps[1]["result"] as? [String: String], ["$pref": "*"])
        XCTAssertEqual(steps[2]["status"] as? Int, Int(errSecParam))
        XCTAssertNil(steps[2]["result"])

        // Bools must stay bools in the JSON text, distinct from the number 0.
        let text = try XCTUnwrap(String(data: data, encoding: .utf8))
        XCTAssertTrue(text.contains("\"sync\" : false"))
        XCTAssertTrue(text.contains("\"bsiz\" : 256"))
    }

    func testUnresolvedReferenceThrows() {
        XCTAssertThrowsError(try Runner(backend: .system).resolve("$missing", [:]))
    }

    func testKeyRefShape() throws {
        var err: Unmanaged<CFError>?
        let key = try XCTUnwrap(SecKeyCreateRandomKey(["type": "73", "bsiz": 256] as CFDictionary, &err))
        var normalizer = Normalizer()
        let normalized = normalizer.normalize(key, context: .init("copy", ["class": "keys"]))
        let shape = try XCTUnwrap(normalized as? [String: [String: Any]])
        XCTAssertEqual(shape["$key"]?["type"] as? String, "73")
        XCTAssertEqual(shape["$key"]?["bsiz"] as? Int, 256)
    }
}
