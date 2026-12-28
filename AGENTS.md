# Agent instructions: g80-app-diag

A diagnostic app for a real car. `README.md` says what it does, `docs/BLUETOOTH.md` and `docs/DIAGNOSTICS.md` how.

| File | What |
|---|---|
| `diag.c` | the screens (UI process, SDK, timers only) |
| `dg_engine.c` | the engine process: orders in, events out (the list is in `diag.c` `on_event` and `dg_engine.c` `order`) |
| `dg_bt.c` | asks the launcher for the car's Bluetooth (`bt` lines, by way of `diag.c`); the dongle is a socket |
| `dg_elm.c`, `dg_proto.c` | the dongle; the protocols, decoders and `dg_allowed` |
| `dg_sim.c` | the demo car, also the car of the tests |
| `dg_signals.h`, `dg_sim_data.h` | generated: `tools/make_tables.py` |

## Rules of this app

1. **`dg_allowed` stays the only way to the car, and stays read-only plus clearing codes.** No session change, security access,
   writes, routines, resets or programming. A new service needs the owner's yes and a source better than a forum post.
2. **Bluetooth goes through the launcher only** (g80-platform spec 30 section 13): this app never opens the module or touches the phone app.
   Every change to `dg_bt.c` or `dg_engine.c` needs `tests/test_bt.py`, and `tests/emulator_e2e.sh` before a release.
3. A decoder needs a recorded answer from a car in `tests/captures`. No invented values, and no invented texts for unknown codes.
4. Never commit reports, `last_session.txt`, `car_check_*.txt`, VINs, or addresses of real devices.

## 2. Build and test

```bash
./test.sh && ./package.sh
```

- Check: `test.sh: all passed`; `symcheck OK`; `dist/<id>-<VERSION>.g80pkg` exists and
  `PYTHONPATH=$G80_PLATFORM/g80card python3 -m g80card check dist/*.g80pkg` exits 0.
- Look at the screenshots in `build/host/diag/ui_*/run/*.png` (read them as images) after every visible
  change. The text must be readable at arm's length in a car: body text 30 px or more, titles 44 px or more.

## 3. Write the app

Change `diag.c` and extend the key scripts in `tests/ui` (`shot <name>`, `key <name> press [n]`,
`expect-title <text>`, `wait <ms>`; key names: `jog tune push tunepush up down left right ul ur dl dr back menu home seek+ seek-`;
see `g80-platform/specs/20_sdk.md`). Rules the launcher enforces or owners depend on:

1. **BACK**: go back one level; with nothing to go back to, call `g80_back_unhandled()` (the launcher closes
   the app). An app that ignores BACK is killed after 150 ms.
2. **Background**: in `on_bg`, stop timers and animation within 100 ms (use `G80_TIMER_BG` only for work that
   must go on). `on_quit`: save within 2 s, with `g80_write_atomic`.
3. **Files**: write only under `g80_save_path` / `g80_data_path` (the card's `Documents/<id>/`). Never write
   to the app's own folder or the head unit's disk.
4. **Driving**: nothing that needs reading or typing while the car moves; the owner uses it parked or as a
   passenger. Big targets for touch (at least 96 px), everything also works with the jog dial.
5. **Libraries**: only what the car has (`flags.sh target-xlibs`); the target build's `symcheck` proves it.
   Add `.c` files to `SRCS` in `build.sh`.
6. **Size**: set `min_free_mb` in `app.json` to what the app needs on the card at run time.

Check after each change: `./test.sh` passes and the screenshots show what you meant.

## 4. Versions

- `VERSION` (semver) is the package version owners see ("CarPlay: 1.1.0 → 1.2.0" in the installer). Raise
  it for every release: patch for fixes, minor for new features, major for anything an older launcher or
  older saved data cannot cope with.
- `app.json` `"version"` is the launcher protocol's app version (an integer); leave it unless the spec says.
- `package.cfg` `requires_core` = the oldest `g80.core` (launcher) the app needs; `media` = `sd,usb`, or `sd`
  only when the app needs the car's USB port for something else (as CarPlay does).

## 5. Release and list (only when the owner asks)

1. Set `VERSION`, run step 2's check, commit.
2. `git tag v$(cat VERSION) && git push origin main v$(cat VERSION)`. The release workflow refuses a tag
   that differs from `VERSION`. Check: `gh run list -w Release -L 1` ends `success` and the release has
   `<id>-<VERSION>.g80pkg`.
3. In the owner's source repository:
   `python3 tools/g80source.py add https://github.com/<owner>/<repo>/releases/download/v<VERSION>/<id>-<VERSION>.g80pkg`,
   then `python3 tools/g80source.py check`, commit, push. Its workflow signs and publishes the index. Check:
   `https://<owner>.github.io/<source repo>/index.json` lists the version.

## Never

- Commit firmware bytes or anything copied from the head unit, phone captures, pairing identities, keys or
  signing seeds.
- Push, tag or release without the owner asking.
- Put instructions for a person at the car in a document: anything that needs a human at the car runs as
  guided, timed on-screen steps (`g80-platform/docs/guided_cards.md`).
