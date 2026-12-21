# S9. UI: native Bluetooth settings menu or a custom appliance? (ANALYSIS, recommendation below)

Question: is it more sustainable to integrate with AppleTV.app's own Bluetooth settings menu, or to write a custom app (an appliance on the main menu) that the Bluetooth button leads to?

## What the box looks like (recon 2026-12-21)

- AppleTV.app (`/Applications/AppleTV.app/AppleTV`) links `BluetoothManager.framework`, `MobileBluetooth.framework` and `MediaRemote.framework`. Its Bluetooth UI is a `BluetoothController` class. [device, `otool -L` + strings]
- `BluetoothManager` / `MobileBluetooth` are client libraries for **BTServer** (XPC). They do not talk to the chip.
- Our design **unloads BTServer**: `btsink` owns the HCI ctl socket exclusively (HANDOFF S0). So the native menu has **no backend** while `btsink` runs: it will show Bluetooth as off or unavailable, and anything it pairs would go nowhere.
- The box is jailbroken with MobileSubstrate (`/Library/MobileSubstrate/DynamicLibraries`: `beigelist*`, `0bacon`, etc.). `beigelist` loads third-party appliances. Third-party appliances already installed and working: `JellyfinTV.frappliance`, `SendspinTV.frappliance`, `Kodi.frappliance`, `WireGuardPairing.frappliance`, `ExampleTV.frappliance`. So the toolchain and the pattern for our own appliance already exist in `~/Developer/JellyfinTV`.
- The firmware is frozen at 8.4.4 (build 12H1006). Apple will never ship an update for it. So "fragile across OS updates" matters much less than usual: whatever we hook stays where it is.

## Option A: make the native menu work

Two ways:
- **A1. Reimplement BTServer's XPC interface in `btsink`** so the stock `BluetoothManager` talks to us. The XPC protocol is private and undocumented, BTServer is 17 MB of disassembly, and the menu also expects device classes, HID, battery and so on. Weeks of reverse engineering. Not recommended.
- **A2. Substrate-hook `BluetoothController` / `BluetoothManager`** inside AppleTV.app so the menu's data comes from `btsink` (device list, pair, forget, connect). Smaller than A1, but it means reversing the BackRow menu controller and every `BluetoothManager` method it calls (`powered`, `pairedDevices`, `connectDevice:` etc.). The stock menu also has no place for now-playing metadata or play/pause, so A2 still needs a second UI for S6.

Cost: high. Payoff: pairing UI looks stock. Risk: a hook bug crashes AppleTV.app (the whole UI), not just our feature.

## Option B: custom appliance (recommended)

A `BluetoothTV.frappliance` built like `JellyfinTV.frappliance`:
- Main-menu entry "Bluetooth Audio". Pages: **Now Playing** (title, artist, album, progress bar, artwork, play/pause/next/prev mapped to the remote), **Devices** (bonded list, forget, "make discoverable for 2 min"), **Settings** (name, auto-accept on/off, volume behaviour).
- Talks to `btsink` only through the S6 interface: read `/var/mobile/bt/nowplaying.json`, write lines into `/var/mobile/bt/btsink.cmd`. Add commands as needed (`discoverable <secs>`, `forget <addr>`, `devices` writing a `devices.json`). No private Apple Bluetooth API at all.
- Optional extra, small and isolated: a Substrate hook that only makes the stock Settings, Bluetooth row open our appliance instead of `BluetoothController`. One method swizzle, easy to remove. This gives the "button in the native UI" without depending on how the stock menu works inside.
- Optional: publish now-playing to `MediaRemote` so the system's own now-playing screen / screensaver shows the BT track (`MRMediaRemoteSetNowPlayingInfo` is private; test separately).

Why it is more sustainable:
- The daemon and the UI are separate processes with a plain text interface. Either can crash or be replaced without taking the other down, and both can be tested over ssh.
- It needs no knowledge of BTServer's private protocol, which is the expensive unknown in Option A.
- The user already has a working appliance toolchain and three shipped appliances, so the build, signing and install path is known.
- Metadata, transport controls and artwork (S6) have no home in the stock menu anyway.

## Recommendation

**Build Option B** (custom appliance + file/FIFO interface). Add the one-method redirect hook from the stock Bluetooth row later, only if the entry point matters. Do not attempt A1. Revisit A2 only if a stock-looking pairing flow becomes a requirement.

## Outcome (S11, 2026-12-21)

Built as recommended: `BluetoothTV.frappliance` plus the one-method hook. The Settings row is code, not a plist: `-[SettingsGeneralViewController _bluetoothSettingSelected]` pushes `SettingsBluetoothController`. Answers to the questions below: the row is that method (hooked); the appliance, running as `mobile`, reads the JSON files and writes the FIFO. The stock screen with BTServer unloaded was not opened. See [S11](S11-bluetoothtv-app.md).

## Open questions (at the time of the analysis)

- Which BackRow class draws the Settings, Bluetooth row, and is it a plist-driven menu (easy to redirect) or code? Dump `BluetoothController`'s methods with `class-dump` on the decrypted AppleTV binary.
- Does the stock menu misbehave (hang, spin) when BTServer is unloaded? Open it once while `btsink` runs and note what it shows.
- Can a `mobile`-user appliance read `/var/mobile/bt/nowplaying.json` (file is root-owned, mode 0644: yes for reading) and write the FIFO (mode 0666: yes)? Verify from the appliance.

Back to the index: [`HANDOFF.md`](../../HANDOFF.md).
