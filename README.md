# Apex

A small low-poly time-trial racer for the NumWorks calculator (as an external app), with a Mac version of the same game.

Three tracks (Valley, Ridge, Flow), drifting, kerbs, suspension, a corkscrew, and a ghost car of your best lap.

## Play it

Download the latest release from the [Releases page](../../releases). It holds `apex.nwa` for the calculator, `Apex.app` for Apple-chip Macs, and `How to install.txt` with step-by-step instructions.

Calculator keys: `(` accelerate, `x` brake, `6` / `/` steer, `4` handbrake, `EXE` restart, `OK` menu, `Back` quit.
Mac keys: arrows or WASD, Space handbrake, R restart, Tab menu, Esc quit.

## Build it

Needs the [NumWorks Epsilon](https://github.com/numworks/epsilon) source next to this folder (`../numworks-epsilon/epsilon`, or set `EPSILON=`), with its simulator built, plus `arm-none-eabi-gcc` for the calculator build.

- `make` builds the simulator app, `make run` plays it, `make test` runs the autopilot self-test
- `make device` builds `output/device/apex.nwa`, `make install` puts it on a plugged-in calculator (replaces its other external apps)
- `make mac` builds `output/mac/Apex.app`

`tuning.txt` sets the driving physics for the Mac build. `tools/track_check.py` checks a track layout for overlaps and slopes.
