import Foundation
import Security

/// The six entry points a keychain implementation must provide. `system` is the real Security.framework.
public struct Backend {
    public var add: (CFDictionary) -> (OSStatus, CFTypeRef?)
    public var copyMatching: (CFDictionary) -> (OSStatus, CFTypeRef?)
    public var update: (CFDictionary, CFDictionary) -> OSStatus
    public var delete: (CFDictionary) -> OSStatus
    public var createRandomKey: (CFDictionary) -> (OSStatus, SecKey?)
    // swiftlint:disable:next large_tuple
    public var generatePair: (CFDictionary) -> (OSStatus, SecKey?, SecKey?)

    public init(add: @escaping (CFDictionary) -> (OSStatus, CFTypeRef?),
                copyMatching: @escaping (CFDictionary) -> (OSStatus, CFTypeRef?),
                update: @escaping (CFDictionary, CFDictionary) -> OSStatus,
                delete: @escaping (CFDictionary) -> OSStatus,
                createRandomKey: @escaping (CFDictionary) -> (OSStatus, SecKey?),
                // swiftlint:disable:next large_tuple
                generatePair: @escaping (CFDictionary) -> (OSStatus, SecKey?, SecKey?)) {
        self.add = add
        self.copyMatching = copyMatching
        self.update = update
        self.delete = delete
        self.createRandomKey = createRandomKey
        self.generatePair = generatePair
    }

    public static let system = Backend(
        add: { var out: CFTypeRef?; return (SecItemAdd($0, &out), out) },
        copyMatching: { var out: CFTypeRef?; return (SecItemCopyMatching($0, &out), out) },
        update: { SecItemUpdate($0, $1) },
        delete: { SecItemDelete($0) },
        createRandomKey: {
            var err: Unmanaged<CFError>?
            let key = SecKeyCreateRandomKey($0, &err)
            return (err.map { OSStatus(CFErrorGetCode($0.takeRetainedValue())) } ?? errSecSuccess, key)
        },
        generatePair: {
            var pub: SecKey?, priv: SecKey?
            return (SecKeyGeneratePair($0, &pub, &priv), pub, priv)
        }
    )
}

public struct Script {
    public struct Step {
        public var operation: String        // plist `op`: add, copy, update, delete, createRandomKey, generatePair
        public var dict: [String: Any]
        public var update: [String: Any]?
        public var save: String?            // name the result can be referred to by later, as "$name"
        public var expect: OSStatus?        // the script author's guess; only reported, never compared
    }
    public var name: String
    public var steps: [Step]

    public static func loadAll() throws -> [Script] {
        guard let dir = Bundle.module.url(forResource: "Scripts", withExtension: nil) else { return [] }
        return try FileManager.default.contentsOfDirectory(at: dir, includingPropertiesForKeys: nil)
            .filter { $0.pathExtension == "plist" }
            .sorted { $0.lastPathComponent < $1.lastPathComponent }
            .map { try load($0) }
    }

    public static func load(_ url: URL) throws -> Script {
        let plist = try PropertyListSerialization.propertyList(from: Data(contentsOf: url), format: nil)
        guard let raw = (plist as? [String: Any])?["steps"] as? [[String: Any]] else {
            throw HarnessError.badScript(url.lastPathComponent, "missing `steps` array")
        }
        let steps = try raw.enumerated().map { index, step -> Step in
            guard let operation = step["op"] as? String, Runner.operations.contains(operation),
                  let dict = step["dict"] as? [String: Any] else {
                throw HarnessError.badScript(url.lastPathComponent, "step \(index) needs a known `op` and a `dict`")
            }
            return Step(operation: operation, dict: dict, update: step["update"] as? [String: Any],
                        save: step["save"] as? String, expect: (step["expect"] as? NSNumber)?.int32Value)
        }
        return Script(name: url.deletingPathExtension().lastPathComponent, steps: steps)
    }
}

public enum HarnessError: Error, CustomStringConvertible {
    case badScript(String, String)
    case unresolved(String)

    public var description: String {
        switch self {
        case let .badScript(file, why): return "\(file): \(why)"
        case let .unresolved(ref): return "unresolved reference \(ref)"
        }
    }
}

public struct Runner {
    static let operations: Set = ["add", "copy", "update", "delete", "createRandomKey", "generatePair"]
    static let classes = ["genp", "inet", "cert", "keys"]

    public var backend: Backend
    public var report: (String) -> Void = { _ in }

    public init(backend: Backend) { self.backend = backend }

    public func reset() {
        for cls in Runner.classes {
            _ = backend.delete(["class": cls, "sync": "syna"] as CFDictionary)
        }
    }

    public func run(_ script: Script) throws -> Data {
        reset()
        defer { reset() }
        var saved: [String: Any] = [:]
        var normalizer = Normalizer()
        var steps: [[String: Any]] = []

        for (index, step) in script.steps.enumerated() {
            let dict = try resolve(dict: step.dict, saved)
            let (status, result) = try execute(step, dict, saved)
            if let name = step.save, let result { saved[name] = result }
            if let expect = step.expect, expect != status {
                report("\(script.name) step \(index) (\(step.operation)): expected \(expect), got \(status)")
            }
            var entry: [String: Any] = ["op": step.operation, "status": Int(status)]
            if let result { entry["result"] = normalizer.normalize(result, context: .init(step.operation, dict)) }
            steps.append(entry)
        }
        let transcript: [String: Any] = ["case": script.name, "steps": steps]
        return try JSONSerialization.data(withJSONObject: transcript, options: [.prettyPrinted, .sortedKeys])
    }

    private func execute(_ step: Script.Step, _ dict: [String: Any],
                         _ saved: [String: Any]) throws -> (OSStatus, Any?) {
        let cfDict = dict as CFDictionary
        switch step.operation {
        case "add": return backend.add(cfDict)
        case "copy": return backend.copyMatching(cfDict)
        case "update":
            let changes = try resolve(dict: step.update ?? [:], saved)
            return (backend.update(cfDict, changes as CFDictionary), nil)
        case "delete": return (backend.delete(cfDict), nil)
        case "createRandomKey": return backend.createRandomKey(cfDict)
        default:
            let (status, pub, priv) = backend.generatePair(cfDict)
            guard let pub, let priv else { return (status, nil) }
            return (status, ["pub": pub, "priv": priv])
        }
    }

    func resolve(dict: [String: Any], _ saved: [String: Any]) throws -> [String: Any] {
        try dict.mapValues { try resolve($0, saved) }
    }

    /// Replaces string values "$name" / "$name.path.to.value" with saved results. "$$" escapes a literal "$".
    func resolve(_ value: Any, _ saved: [String: Any]) throws -> Any {
        switch value {
        case let dict as [String: Any]: return try resolve(dict: dict, saved)
        case let array as [Any]: return try array.map { try resolve($0, saved) }
        case let string as String where string.hasPrefix("$$"): return String(string.dropFirst())
        case let string as String where string.hasPrefix("$"):
            var parts = string.dropFirst().split(separator: ".").map(String.init)
            guard var current = saved[parts.removeFirst()] else { throw HarnessError.unresolved(string) }
            for part in parts {
                if let dict = current as? [String: Any], let next = dict[part] {
                    current = next
                } else if let array = current as? [Any], let index = Int(part), array.indices.contains(index) {
                    current = array[index]
                } else if part == "pub", CFGetTypeID(current as CFTypeRef) == SecKeyGetTypeID(),
                          let pub = SecKeyCopyPublicKey(unsafeBitCast(current as CFTypeRef, to: SecKey.self)) {
                    current = pub
                } else {
                    throw HarnessError.unresolved(string)
                }
            }
            return current
        default: return value
        }
    }
}
