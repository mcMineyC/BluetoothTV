# S6. AVRCP: metadata channel and play/pause (CODE + partly DEVICE-OK)

Goal: expose now-playing details (artist, album, title, playback progress, artwork) to a UI on the box, and let that UI send play/pause/next/prev to the phone.

| Feature | Status | Notes |
|---|---|---|
| AVRCP connection (controller + target roles, SDP records) | DEVICE-OK | Mac opens it itself after A2DP. If a source does not, we connect 2 s after A2DP signalling |
| Play / pause / next / prev to the source | DEVICE-OK (pause) | `pause` suspended the Mac's stream, user confirmed Spotify paused. next/prev not tried |
| Absolute volume from the source | DEVICE-OK | Mac volume changes moved the gain (78 to 84 of 127) |
| Playback status (playing / paused / stopped) | DEVICE-OK | from notifications and GetPlayStatus. The Mac's status flaps between playing and stopped |
| Title / artist / album / genre / track numbers | CODE, **no data from a Mac** | Mac never answers GetElementAttributes. Test with an iPhone/Android |
| Length and position | CODE, **0/0 from a Mac** | Mac answers GetPlayStatus with length 0, position 0 |
| Artwork | TODO | AVRCP 1.6 cover art (BIP over OBEX), see below |
| Metadata file + command FIFO | DEVICE-OK | see interface below |

## Interface for a UI (`btsink/media_ctl.c`)

State file, rewritten atomically (`.tmp` + `rename`) on each change: `/var/mobile/bt/nowplaying.json` (`BTSINK_DIR` moves it).
```json
{
  "connected": true,
  "device": "88:66:5A:0A:DE:4C",
  "status": "playing",
  "title": "", "artist": "", "album": "", "genre": "",
  "track": 0, "total_tracks": 0,
  "length_ms": 0,
  "position_ms": 0,
  "position_at": 1797880065.407,
  "volume": 84,
  "artwork": null,
  "updated_at": 1797880065.409
}
```
`position_at` is the Unix time at which `position_ms` was true. A UI extrapolates `position_ms + (now - position_at) * 1000` while `status` is `playing`. Position is refreshed by GetPlayStatus every 1 s while playing, and by `PLAYBACK_POS_CHANGED` if the source supports it.

Commands, one per line, into the FIFO `/var/mobile/bt/btsink.cmd` (mode 0666, so a `mobile`-user app can write):
```sh
echo toggle > /var/mobile/bt/btsink.cmd   # play | pause | toggle | stop | next | prev | vol <0..127> | refresh
```
`vol` sets our gain and tells the source (`avrcp_target_volume_changed`), so the phone's slider follows. Each command logs `[ctl] <cmd> -> status 0xNN` (BTstack status of sending it, not the source's reply).

Why a file + FIFO rather than a socket or XPC: the consumer will be an Apple TV appliance (S9) running as `mobile` in AppleTV.app. Reading a JSON file and writing a line to a FIFO needs no IPC framework, works from ssh for testing, and survives either side restarting. A UNIX socket with push updates is the natural upgrade if polling the file is too slow (it is cheap: one stat per second).

## Findings with the Mac as source (2026-12-21)

- Spotify and Music.app both: GetCapabilities answered (`PLAYBACK_STATUS_CHANGED TRACK_CHANGED PLAYER_APPLICATION_SETTING_CHANGED NOW_PLAYING_CONTENT_CHANGED AVAILABLE_PLAYERS_CHANGED ADDRESSED_PLAYER_CHANGED UIDS_CHANGED`). No `PLAYBACK_POS_CHANGED`.
- GetElementAttributes (PDU 0x20) is **never answered**, neither with count 0 ("all", what `avrcp_controller_get_now_playing_info` sends) nor with an explicit list of 7 ids (current code, `request_info()`). No reject either, so BTstack's request just stays pending.
- GetPlayStatus (PDU 0x30) is answered every time with length 0, position 0, status playing.
- In the first service run the Mac did not answer GetCapabilities at all on its reconnect. Later connections did.
- Conclusion [inference]: macOS acts as an AVRCP target for transport control and status only. Metadata needs a phone. **Next: pair an iPhone (iOS sends title/artist/album/length/position) and an Android phone, and capture with `BTSINK_HCIDUMP=1`.**

## Artwork (TODO)

AVRCP 1.6 cover art: the controller gets an image handle in GetElementAttributes (attribute 8, `AVRCP_MEDIA_ATTR_DEFAULT_COVER_ART`), then fetches the JPEG over a separate OBEX (BIP) connection on L2CAP in ERTM mode. BTstack supports it (`avrcp_cover_art_client.c`, `goep_client.c`, `obex_*.c`; see `example/a2dp_sink_demo.c`). Needed:
- `btstack_config.h`: `ENABLE_L2CAP_ENHANCED_RETRANSMISSION_MODE`, `ENABLE_GOEP_L2CAP`, `ENABLE_AVRCP_COVER_ART`; add the controller feature bit `AVRCP_CONTROLLER_SUPPORTED_FEATURE_COVER_ART_GET_LINKED_THUMBNAIL` to our SDP record.
- Sources: `avrcp_cover_art_client.c`, `goep_client.c`, `obex_parser.c`, `obex_message_builder.c`, `obex_srm_client.c`, `obex_iterator.c` (check the `a2dp_sink_demo` link line in `example/Makefile.inc`).
- Write the thumbnail to `/var/mobile/bt/artwork.jpg` and set `"artwork": "/var/mobile/bt/artwork.jpg"` (with a counter or hash so a UI knows it changed).
- Source support: iOS 13+ and recent Android send cover art. The Mac will not (no metadata at all). Do this after the phone metadata test passes.

Back to the index: [`HANDOFF.md`](../../HANDOFF.md).
