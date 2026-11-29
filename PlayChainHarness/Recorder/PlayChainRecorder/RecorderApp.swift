import SwiftUI
import Security
import HarnessCore

/// Runs every harness script against the real keychain and writes one transcript per case.
/// Build as Mac Catalyst, signed with a team (the keychain needs the application-identifier entitlement),
/// then copy the output folder's contents into PlayChainHarness/Transcripts/.
@main
struct RecorderApp: App {
    var body: some Scene {
        WindowGroup { RecorderView() }
    }
}

struct RecorderView: View {
    @State private var log: [String] = []
    @State private var running = false

    private let outDir = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
        .appendingPathComponent("PlayChainTranscripts")

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Button(running ? "Recording…" : "Record all cases", action: record).disabled(running)
            Text("Output: \(outDir.path)").font(.caption).textSelection(.enabled)
            ScrollView {
                Text(log.joined(separator: "\n"))
                    .font(.system(.caption, design: .monospaced))
                    .textSelection(.enabled)
                    .frame(maxWidth: .infinity, alignment: .leading)
            }
        }
        .padding()
        .task { record() }
    }

    private func record() {
        running = true
        log = []
        let dir = outDir
        Task.detached {
            let lines = Self.recordAll(to: dir)
            await MainActor.run {
                log = lines
                running = false
            }
        }
    }

    private nonisolated static func recordAll(to dir: URL) -> [String] {
        var lines: [String] = []
        func say(_ line: String) { lines.append(line); print(line) }

        // Without the entitlement every call fails with -34018 and the transcripts would be garbage.
        let probe = ["class": "genp", "acct": "playchain.probe", "v_Data": Data()] as CFDictionary
        let status = SecItemAdd(probe, nil)
        _ = SecItemDelete(["class": "genp", "acct": "playchain.probe"] as CFDictionary)
        guard status == errSecSuccess || status == errSecDuplicateItem else {
            say("Keychain unusable (status \(status)). Sign the app with a development team and run again.")
            return lines
        }

        do {
            try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
            var runner = Runner(backend: .system)
            runner.report = { say("note: \($0)") }
            for script in try Script.loadAll() {
                let transcript = try runner.run(script)
                try transcript.write(to: dir.appendingPathComponent(script.name + ".json"))
                say("recorded \(script.name) (\(script.steps.count) steps)")
            }
            say("Done. Copy \(dir.path)/*.json into PlayChainHarness/Transcripts/")
        } catch {
            say("error: \(error)")
        }
        return lines
    }
}
