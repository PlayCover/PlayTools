# NIKKE windowed startup on macOS

Tested locally with NIKKE 154.8 (6), bundle ID `com.proximabeta.nikke`, and
PlayTools based on `fbc88801b63c791e4ef597a2746676c69864ccc6`.

The original launch reached a repeated Foundation KVO / UnityFramework call
sequence before UIKit finished launching. The crash reports contain 512 frames
and SIGSEGV near the stack pointer. The observed property is unknown.
Deferring services alone and skipping display setup alone both reproduced the
failure. The working build keeps menu registration and the windowed-mode
override, leaves screen geometry to UIKit and starts the input services on
the application launch notification. The subscription hook uses an Objective-C
object parameter because Xcode 27 marks VSSubscription unavailable on Catalyst.

## Verification

1. Build the PlayTools scheme for Mac Catalyst, Release, arm64. Use the framework
   embedded in this game's app only. Leave the shared PlayTools installation alone.
2. Verify the running process loads the image from the game's Frameworks directory.
   Confirm that the keymapping menu appears and the window can resize to 1920×1080.
3. Leave PlayCover in front. In an ok-nikke input session, open the notice
   from the title screen, then close it. Verify both screen changes, the
   frontmost process, cursor position and restoration of the keymap files.
4. Quit and reopen the game without diagnostic environment variables. Verify
   the window size and repeat the mapped click test.

The existing MacInteraction.swipe implementation waits for foreground.
Do not count a successful mapped tap as a successful drag.
An app update or reinstalling PlayTools may replace this local build.
