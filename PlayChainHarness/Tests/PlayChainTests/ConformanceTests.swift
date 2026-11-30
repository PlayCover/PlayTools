import XCTest
import HarnessCore
import PlayChain

final class ConformanceTests: XCTestCase {
    static let transcripts = URL(fileURLWithPath: #filePath)
        .deletingLastPathComponent().deletingLastPathComponent().deletingLastPathComponent()
        .appendingPathComponent("Transcripts")

    /// Steps whose result isn't compared (status still is): Limit One over several matches, where the real
    /// keychain's pick follows its SQLite index order and PlayChain deliberately takes the oldest item.
    static let unorderedOne: [String: Set<Int>] = ["genp_order": [7]]

    func testMatchesRecordedTranscripts() throws {
        var compared = 0
        for script in try Script.loadAll() {
            let url = Self.transcripts.appendingPathComponent(script.name + ".json")
            guard let expected = try? Data(contentsOf: url) else { continue }
            let actual = try Runner(backend: .playChain(freshDatabase: script.name)).run(script)
            let skip = Self.unorderedOne[script.name] ?? []
            XCTAssertEqual(try canonical(actual, skipping: skip), try canonical(expected, skipping: skip),
                           "\(script.name) differs from its recording")
            compared += 1
        }
        if compared == 0 { throw XCTSkip("no transcripts recorded yet") }
    }

    private func canonical(_ transcript: Data, skipping: Set<Int>) throws -> String {
        var json = try XCTUnwrap(JSONSerialization.jsonObject(with: transcript) as? [String: Any])
        var steps = try XCTUnwrap(json["steps"] as? [[String: Any]])
        for index in skipping where steps.indices.contains(index) { steps[index]["result"] = nil }
        json["steps"] = steps
        let data = try JSONSerialization.data(withJSONObject: json, options: [.prettyPrinted, .sortedKeys])
        return try XCTUnwrap(String(data: data, encoding: .utf8))
    }
}

extension Backend {
    static func playChain(freshDatabase name: String) -> Backend {
        let path = FileManager.default.temporaryDirectory
            .appendingPathComponent("PlayChainTests-\(ProcessInfo.processInfo.processIdentifier)")
            .appendingPathComponent(name + ".db").path
        for suffix in ["", "-wal", "-shm"] { try? FileManager.default.removeItem(atPath: path + suffix) }
        let group = "ABCDE12345.io.playcover.PlayChainRecorder" as CFString
        path.withCString { cPath in
            var config = pc_config_t(db_path: cPath, default_group: Unmanaged.passUnretained(group),
                                     groups: nil, log: nil)
            pc_configure(&config)
        }
        return Backend(
            add: { query in
                var out: Unmanaged<CFTypeRef>?
                let status = pc_SecItemAdd(query, &out)
                return (status, out?.takeRetainedValue())
            },
            copyMatching: { query in
                var out: Unmanaged<CFTypeRef>?
                let status = pc_SecItemCopyMatching(query, &out)
                return (status, out?.takeRetainedValue())
            },
            update: { pc_SecItemUpdate($0, $1) },
            delete: { pc_SecItemDelete($0) },
            createRandomKey: { params in
                var error: Unmanaged<CFError>?
                let key = pc_SecKeyCreateRandomKey(params, &error)
                return (error.map { OSStatus(CFErrorGetCode($0.takeRetainedValue())) } ?? errSecSuccess, key)
            },
            generatePair: { params in
                var pub: Unmanaged<SecKey>?, priv: Unmanaged<SecKey>?
                let status = pc_SecKeyGeneratePair(params, &pub, &priv)
                return (status, pub?.takeRetainedValue(), priv?.takeRetainedValue())
            }
        )
    }
}
