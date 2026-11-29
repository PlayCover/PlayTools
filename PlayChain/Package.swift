// swift-tools-version:5.9
import PackageDescription

let package = Package(
    name: "PlayChain",
    platforms: [.macOS(.v13), .iOS(.v15), .macCatalyst(.v15)],
    products: [
        .library(name: "PlayChain", targets: ["PlayChain"])
    ],
    targets: [
        .target(
            name: "PlayChain",
            linkerSettings: [
                .linkedLibrary("sqlite3"),
                .linkedFramework("Security"),
                .linkedFramework("CoreFoundation")
            ]
        )
    ]
)
