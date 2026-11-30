# PlayChain conformance harness

The real keychain is the spec. Each `Sources/HarnessCore/Scripts/*.plist` is one case: a list of
`{op, dict, update?, save?, expect?}` steps using raw SecItem keys (`acct`, `r_Data`, `m_LimitAll`, …).
A string `"$name.path"` refers to an earlier step's saved result (`.pub` gives a key's public half).

- **Record:** open `Recorder/PlayChainRecorder.xcodeproj`, run it as *My Mac (Mac Catalyst)* signed with
  your team, press *Record all cases*, then copy the printed folder's `*.json` into `Transcripts/`.
- **Check:** `swift test` replays every script against PlayChain and diffs against `Transcripts/`.

Dates, persistent refs, UUIDs, key material and the `agrp` team prefix are masked; `klbl`/`sha1` are
numbered per case. Status codes, result shapes and attribute key sets must match exactly.
Re-record only when cases are added or changed.
