# S11. BluetoothTV appliance, Settings hook, Now Playing (DEVICE-OK, phone flows untested)

The UI for btsink, built with FRKit (git submodule `FRKit/`). Code: `app/` (appliance) and `hook/` (MobileSubstrate tweak). Screenshots from the box: `out/ui/`.

| Part | Status | Evidence |
|---|---|---|
| Appliance loads at AppleTV.app start, watcher running | DEVICE-OK | log: `presenter started: running=1` |
| Settings > General > Bluetooth opens the app (Substrate hook) | DEVICE-OK | real remote path, log `opened from Settings` |
| Main-menu icon "Bluetooth" | DEVICE-OK | |
| Bluetooth on/off, Discoverable on/off, Name, Pairing Code | DEVICE-OK (on/off, discoverable) | `out/ui/home.jpg` |
| Device list: My Devices (connected state), Other Devices (scan results) | DEVICE-OK | scan found two devices with names |
| Scan only while the screen is visible | DEVICE-OK | `scan start` on appear and every 8 s, `scan stop` on leave; daemon lease 25 s |
| Device screen: Connect/Disconnect, Forget (confirm) | DEVICE-OK (connect, disconnect, dialog) | `out/ui/device.jpg`, `out/ui/forget.jpg` |
| Pairing prompt (compare / confirm / passkey / PIN / pairing...) | UI DEVICE-OK with demo data; real pairing untested | `out/ui/prompt.jpg`, `out/ui/prompt-pin.jpg` |
| Now Playing: metadata, progress, play/pause, next/prev, volume | UI DEVICE-OK with a hand-written `nowplaying.json` | `out/ui/nowplaying.jpg` |
| Now Playing opens on play, closes on disconnect | DEVICE-OK with a hand-written `nowplaying.json` | stack before/after |
| Now Playing from Settings (Now Playing row) | DEVICE-OK | |

## Build and install

```sh
git submodule update --init            # once after a clone, then: make -C app sdk
cd app
make                                  # build/BluetoothTV.frappliance + build/BluetoothTVHook.dylib (FRKIT ?= ../FRKit)
make install IP=192.168.1.67          # appliance + main-menu icon, restarts the UI
make install-hook IP=192.168.1.67     # /Library/MobileSubstrate/DynamicLibraries/BluetoothTVHook.{dylib,plist}, restarts the UI
make uninstall-hook IP=192.168.1.67   # Settings > Bluetooth opens the stock screen again
make log IP=192.168.1.67              # /var/mobile/Library/Logs/BluetoothTV.log
```
btsink must be running (`bash bt.sh btsink-start`); without it the screen says so. The UI restart takes about a minute, and ssh may time out during it.

## How it fits together

- `BTVBridge` connects to btsink's socket `/var/mobile/bt/btsink.sock` (S10, `state_sock.c`). The daemon pushes both states on connect and every change after that, and the bridge posts `BTVStateChanged`. Commands go back over the same socket. EOF means the daemon is gone: the state is cleared, `running` turns NO, and the bridge retries every second. Seen after `killall btsink`: launchd restarted the daemon and the app was back within ~1 s. No polling and no pid check any more.
- `BTVPresenter` starts from the bundle constructor, so it runs whenever AppleTV.app runs, not only while the app is open:
  - **pairing prompt** pushed on top of anything while `bluetooth.json` has `pairing`, popped when it is gone. It wakes the screensaver (`ATVScreenSaverManager _updateActivity:`).
  - **Now Playing opens** when a connected source changes to `playing`, if "Show Now Playing" is Automatically (default). It does not open over a controller whose class name contains Player/Video/Movie [inference: covers FRKPlayer and the stock players].
  - **Now Playing closes** when `connected` goes false, or moves on to another app's source that is playing.
  - The screen is FRKit's `FRKNowPlaying`. `BTVNowPlaying.m` publishes the connected device to FRKit's `FRKMediaCenter` as `bluetoothtv.music`, so JellyfinTV and SendspinTV can show and control it too, and hold Select > Sources lists them all. With "Play Several Sources at Once" off, starting another source sends `pause` to the phone. See `FRKit/docs/components/MediaCenter.md`.
  - Menu on Now Playing suppresses the automatic opening until the track title changes, the source reconnects, or playback was not playing for 10 s. The Mac flaps between playing and stopped (S6); without the 10 s rule it would keep reopening.
  - toasts for pairing/connection results.
- `BTVHome`, `BTVDeviceMenu`: `BTVListScreen` = FRKit's `FRKListScreen` (the stock Settings layout: icon tile on the left, title over the list) with the Bluetooth logo, reloaded on every state change. `FRKList` = sectioned rows with the stock focus (dark fill, white outline, glow) and `>` on rows that open a screen. Metrics were measured from a screenshot of the stock General screen (`out/ui/stock-settings-general.jpg`).
- FRKit's own screens (keyboard for the name, confirm dialogs) use the theme (`FRKTheme useSettingsLook`): black, white text, dark-grey accent.

## The Settings hook

`-[SettingsGeneralViewController _bluetoothSettingSelected]` (no arguments) builds the stock `SettingsBluetoothController` and pushes it onto `[self stack]` (disassembly: `out/appletv/bluetoothSettingSelected.s`; class dump: `out/appletv/AppleTV.objc.txt`). `hook/BluetoothTVHook.m` replaces only that method with `MSHookMessageEx` (looked up with `dlsym` from CydiaSubstrate). The replacement calls `+[BTVAppliance btvOpenFromSettings:]`. If the appliance class is missing, it loads the bundle; if it is still missing or the toolkit is not ready, it calls the original. The filter is `com.apple.lowtide` (AppleTV.app's bundle id). The rest of the stock Bluetooth stack (`TVPeripheralManager`, BTServer clients) is untouched.

## Debug channel

Flag `/var/mobile/Library/Caches/bluetoothtvdebug` (on for this box). `FRKit/tools/drive.sh 192.168.1.67 BluetoothTV out.jpg <commands>`:
`home`, `np`, `prompt compare|confirm|passkey|pin` (demo data, does not touch the daemon), `hooktest` (runs the hooked Settings method), `send <daemon command>`, plus FRKit's `key N`, `snap`, `stack`.

## End-to-end test, 2026-12-21 (Mac as the source, UI driven over the debug channel)

- Passed: connect from the TV and from the Mac, disconnect, forget, rename (daemon command), discoverable, power off/on (off refuses connections), scan and its pause while playing, Settings hook, dialogs, Now Playing opening on play and closing on disconnect, "Manually", play/pause/toggle (checked in QuickTime), volume both ways, daemon killed during playback (back with the UI reconnected in 4 s; the source has to connect again).
- Audio: 50 s with the app closed, 2186 packets, 0 underruns, longest gap 70 ms. With the app being driven, most streams had one underrun and one stream had two; the cushion then grew to 200-250 ms.
- Fixed: Now Playing and the pairing prompt opened behind a running screensaver (`_updateActivity:` only restarts the idle timer; `_dismissScreenSaver:` closes the saver). After Connect, the focus jumped to "Forget This Device". The "Paused while audio plays" note was cut off.
- Not proven: next/previous are sent and accepted, but the test source had one track.
- Tools: `macsrc pair|forget <addr>`, debug command `saver` (starts the screensaver).

## Not tested yet (needs a phone)

1. Pair an iPhone and an Android phone from the phone's Bluetooth menu: the prompt must appear with the same code as the phone; Pair → bonded → audio. Don't Pair and the 28 s timeout → rejected.
2. Pair from the TV: Other Devices → phone → prompt → bonded → TV opens A2DP itself.
3. Real metadata in Now Playing (phones send title/artist/album/length/position, S6), automatic open on play and close on disconnect with a real source.
4. Up/Down volume on Now Playing with a phone (the Mac changes our gain, S6).

Back to the index: [`HANDOFF.md`](../../HANDOFF.md).
