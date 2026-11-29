// swift-tools-version:5.9
import PackageDescription

let package = Package(
    name: "PlayChainHarness",
    platforms: [.macOS(.v13), .iOS(.v15), .macCatalyst(.v15)],
    products: [
        .library(name: "HarnessCore", targets: ["HarnessCore"])
    ],
    dependencies: [
        .package(path: "../PlayChain")
    ],
    targets: [
        .target(name: "HarnessCore", resources: [.copy("Scripts")]),
        .testTarget(name: "PlayChainTests", dependencies: [
            "HarnessCore", .product(name: "PlayChain", package: "PlayChain")
        ])
    ]
)
