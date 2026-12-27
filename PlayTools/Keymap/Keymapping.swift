//
//  Keymapping.swift
//  PlayTools
//
//  Created by 이승윤 on 2022/08/29.
//

import Foundation

let keymap = Keymapping.shared

class Keymapping {
    static let shared = Keymapping()

    let bundleIdentifier = Bundle.main.infoDictionary?["CFBundleIdentifier"] as? String ?? ""

    private var keymapIdx: Int
    public var currentKeymap: KeymappingData {
        get {
            getKeymap(path: currentKeymapURL)
        }
        set {
            setKeymap(path: currentKeymapURL, map: newValue)
        }
    }

    private let baseKeymapURL: URL
    private let configURL: URL

    public var keymapConfig: KeymapConfig {
        get {
            do {
                let data = try Data(contentsOf: configURL)
                let config = try PropertyListDecoder().decode(KeymapConfig.self, from: data)
                if !config.keymapOrder.isEmpty {
                    return config
                }
                return defaultConfig()
            } catch {
                print("[PlayTools] Failed to decode config url.\n%@")
                let fallback = defaultConfig()
                if (error as? CocoaError)?.code == .fileReadNoSuchFile {
                    self.keymapConfig = fallback
                }
                return fallback
            }
        }
        set {
            let encoder = PropertyListEncoder()
            encoder.outputFormat = .xml

            do {
                let data = try encoder.encode(newValue)
                try data.write(to: configURL, options: .atomic)
            } catch {
                print("[PlayTools] Keymapping encode failed.\n%@")
            }
        }
    }

    public var currentKeymapURL: URL {
        let order = keymapConfig.keymapOrder
        return order[order.indices.contains(keymapIdx) ? keymapIdx : 0]
    }

    public var currentKeymapName: String {
        currentKeymapURL.deletingPathExtension().lastPathComponent
    }

    init(directory: URL? = nil) {
        baseKeymapURL = directory ?? URL(fileURLWithPath: "/Users/\(NSUserName())/Library/Containers/io.playcover.PlayCover")
            .appendingPathComponent("Keymapping")
            .appendingPathComponent(bundleIdentifier)

        configURL = baseKeymapURL.appendingPathComponent(".config").appendingPathExtension("plist")

        keymapIdx = 0

        loadKeymapData()
    }

    private func constructKeymapPath(name: String) -> URL {
        baseKeymapURL.appendingPathComponent(name).appendingPathExtension("plist")
    }

    private func loadKeymapData() {
        if !FileManager.default.fileExists(atPath: baseKeymapURL.path) {
            do {
                try FileManager.default.createDirectory(
                    atPath: baseKeymapURL.path,
                    withIntermediateDirectories: true,
                    attributes: [:])
            } catch {
                print("[PlayTools] Failed to create Keymapping directory.\n%@")
            }
        }

        let config = keymapConfig
        keymapIdx = config.keymapOrder.firstIndex(of: config.defaultKm) ?? 0
        for path in config.keymapOrder {
            _ = getKeymap(path: path)
        }
    }

    private func getKeymap(path: URL) -> KeymappingData {
        do {
            let data = try Data(contentsOf: path)
            let map = try PropertyListDecoder().decode(KeymappingData.self, from: data)
            return map
        } catch {
            print("[PlayTools] Keymapping decode failed.\n%@")
            if (error as? CocoaError)?.code == .fileReadNoSuchFile {
                return resetKeymap(path: path)
            }
            return KeymappingData(bundleIdentifier: bundleIdentifier)
        }
    }

    private func setKeymap(path: URL, map: KeymappingData) {
        let encoder = PropertyListEncoder()
        encoder.outputFormat = .xml

        do {
            let data = try encoder.encode(map)
            try data.write(to: path, options: .atomic)
        } catch {
            print("[PlayTools] Keymapping encode failed.\n%@")
        }
    }

    public func nextKeymap() {
        keymapIdx = (keymapIdx + 1) % keymapConfig.keymapOrder.count
    }

    public func previousKeymap() {
        let count = keymapConfig.keymapOrder.count
        keymapIdx = (keymapIdx - 1 + count) % count
    }

    @discardableResult
    public func resetKeymap(path: URL) -> KeymappingData {
        let fallback = KeymappingData(bundleIdentifier: bundleIdentifier)
        setKeymap(path: path, map: fallback)
        return fallback
    }

    private func defaultConfig() -> KeymapConfig {
        let defaultURL = constructKeymapPath(name: "default")
        return KeymapConfig(defaultKm: defaultURL, keymapOrder: [defaultURL])
    }

}

struct KeymappingData: Codable {
    var buttonModels: [Button] = []
    var draggableButtonModels: [Button] = []
    var joystickModel: [Joystick] = []
    var mouseAreaModel: [MouseArea] = []
    var bundleIdentifier: String
    var version = "2.0.0"
}

struct KeymapConfig: Codable {
    var defaultKm: URL
    var keymapOrder: [URL]
}
