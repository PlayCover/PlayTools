import Foundation
import Security

/// Turns a SecItem result into JSON that's stable across runs and machines.
/// Status codes, shapes and key sets stay exact; dates, persistent refs, UUIDs, the `agrp` team prefix and
/// key material are masked. `klbl` / `sha1` become numbered `$id`s so "same key" still shows.
public struct Normalizer {
    public struct Context {
        var isKeyClass: Bool
        var isPassword: Bool
        var onlyPersistentRef: Bool
        var onlyRef: Bool

        init(_ operation: String, _ dict: [String: Any]) {
            isKeyClass = dict["class"] as? String == "keys"
                || operation == "createRandomKey" || operation == "generatePair"
            isPassword = ["genp", "inet"].contains(dict["class"] as? String ?? "")
            let flags = ["r_Data", "r_Attributes", "r_Ref", "r_PersistentRef"].filter { (dict[$0] as? Bool) == true }
            onlyPersistentRef = flags == ["r_PersistentRef"]
            onlyRef = flags == ["r_Ref"]
        }
    }

    private var ids: [String: [Data: Int]] = [:]

    public init() {}

    mutating func normalize(_ value: Any, context: Context, key: String? = nil) -> Any {
        let ref = value as CFTypeRef
        switch CFGetTypeID(ref) {
        case CFBooleanGetTypeID(): return CFBooleanGetValue(unsafeBitCast(ref, to: CFBoolean.self))
        case CFNumberGetTypeID(): return value
        case CFStringGetTypeID():
            let string = value as? String ?? ""
            return key == "agrp" ? maskTeam(string) : string
        case CFDateGetTypeID(): return ["$date": "*"]
        case CFDataGetTypeID(): return normalize(data: value as? Data ?? Data(), context: context, key: key)
        case CFArrayGetTypeID(): return normalize(array: value as? [Any] ?? [], context: context)
        case CFDictionaryGetTypeID(): return normalize(dict: value as? [String: Any] ?? [:], context: context)
        case SecKeyGetTypeID(): return normalize(key: unsafeBitCast(ref, to: SecKey.self), context: context)
        case SecCertificateGetTypeID():
            return ["$cert": hex(SecCertificateCopyData(unsafeBitCast(ref, to: SecCertificate.self)) as Data)]
        case let type: return ["$cftype": (CFCopyTypeIDDescription(type) as String?) ?? "?"]
        }
    }

    /// Limit All order is an artefact of securityd's SQLite indexes (recorded: it changes with the query's
    /// attributes), so arrays are compared as sets: sorted by content, with `$id`s numbered after sorting.
    private mutating func normalize(array: [Any], context: Context) -> [Any] {
        func sortKey(_ element: Any) -> String {
            var scratch = Normalizer()
            let json = scratch.normalize(element, context: context)
            let data = (try? JSONSerialization.data(withJSONObject: ["v": json], options: .sortedKeys)) ?? Data()
            return String(data: data, encoding: .utf8) ?? ""
        }
        return array.map { (sortKey($0), $0) }
            .sorted { $0.0 < $1.0 }
            .map { normalize($0.1, context: context) }
    }

    private mutating func normalize(dict: [String: Any], context: Context) -> [String: Any] {
        var out: [String: Any] = [:]
        for (name, value) in dict.sorted(by: { $0.key < $1.key }) {  // sorted: `$id` numbering ignores hash order
            out[name] = name == "UUID" ? ["$uuid": "*"] : normalize(value, context: context, key: name)
        }
        return out
    }

    /// Only the fields both a real and an emulated (e.g. Secure Enclave fallback) key agree on.
    private mutating func normalize(key: SecKey, context: Context) -> [String: Any] {
        let attrs = SecKeyCopyAttributes(key) as? [String: Any] ?? [:]
        var shape: [String: Any] = [:]
        for name in ["type", "kcls", "bsiz"] { shape[name] = attrs[name].map { normalize($0, context: context) } }
        return ["$key": shape]
    }

    private mutating func normalize(data: Data, context: Context, key: String?) -> Any {
        switch key {
        case "klbl", "sha1": return ["$id": "\(key!)#\(id(key!, data))"]
        case "v_PersistentRef", "persistref": return ["$pref": "*"]
        // PlayChain returns the persistent ref where the Mac returns a SecKeychainItem (deliberate deviation).
        case "v_Ref" where context.isPassword: return ["$cftype": "SecKeychainItem"]
        case nil where context.isPassword && context.onlyRef: return ["$cftype": "SecKeychainItem"]
        case "v_Data" where context.isKeyClass: return ["$keydata": "*"]
        case nil where context.onlyPersistentRef: return ["$pref": "*"]
        case nil where context.isKeyClass: return ["$keydata": "*"]
        default: return ["$data": hex(data)]
        }
    }

    private mutating func id(_ kind: String, _ data: Data) -> Int {
        if let existing = ids[kind]?[data] { return existing }
        let next = (ids[kind]?.count ?? 0) + 1
        ids[kind, default: [:]][data] = next
        return next
    }

    /// "ABCDE12345.com.example" → "TEAMID.com.example"
    private func maskTeam(_ group: String) -> String {
        let parts = group.split(separator: ".", maxSplits: 1)
        guard parts.count == 2, parts[0].count == 10,
              parts[0].allSatisfy({ $0.isUppercase || $0.isNumber }) else { return group }
        return "TEAMID." + parts[1]
    }

    private func hex(_ data: Data) -> String { data.map { String(format: "%02x", $0) }.joined() }
}
