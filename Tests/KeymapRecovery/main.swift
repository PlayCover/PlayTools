// From the repository root, run:
// swiftc PlayTools/Editor/Models/Elements/Element.swift PlayTools/Keymap/Keymapping.swift \
//   Tests/KeymapRecovery/main.swift -o /tmp/keymap-test && /tmp/keymap-test
import Foundation

let root = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
defer { try? FileManager.default.removeItem(at: root) }

// A regular file in place of a parent directory fails even when the test runs as root.
let blocked = root.appendingPathComponent("blocked")
try Data().write(to: blocked)
let inaccessible = Keymapping(directory: blocked.appendingPathComponent("child"))
inaccessible.nextKeymap()
inaccessible.previousKeymap()
precondition(inaccessible.currentKeymapName == "default")
precondition(inaccessible.currentKeymap.buttonModels.isEmpty)

let config = root.appendingPathComponent(".config.plist")
let first = root.appendingPathComponent("default.plist")
let second = root.appendingPathComponent("second.plist")
let original = Keymapping(directory: root)
precondition(original.currentKeymapURL == first)
precondition(FileManager.default.fileExists(atPath: first.path))
let invalid = Data("invalid".utf8)
try invalid.write(to: config)
try invalid.write(to: first)
let corrupted = Keymapping(directory: root)
precondition(corrupted.currentKeymap.buttonModels.isEmpty)
for file in [config, first] {
    let saved = try Data(contentsOf: file)
    precondition(saved == invalid)
}
original.keymapConfig = KeymapConfig(defaultKm: second, keymapOrder: [])
precondition(original.currentKeymapURL == first)
original.keymapConfig = KeymapConfig(defaultKm: second, keymapOrder: [first, second])
let recovered = Keymapping(directory: root)
precondition(recovered.currentKeymapURL == second)
recovered.currentKeymap = KeymappingData(bundleIdentifier: "saved")
precondition(recovered.currentKeymap.bundleIdentifier == "saved")
recovered.nextKeymap()
precondition(recovered.currentKeymapURL == first)
recovered.previousKeymap()
precondition(recovered.currentKeymapURL == second)
original.keymapConfig = KeymapConfig(defaultKm: second, keymapOrder: [first])
precondition(recovered.currentKeymapURL == first)
print("PASS: unreachable, missing, corrupt, empty, ordered and changed keymaps")
