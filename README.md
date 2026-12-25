# touch-to-osc

![A USB touchscreen feeds touch-to-osc, which sends every touch as OSC over UDP](assets/diagram.svg)

Reads USB touchscreens on Linux and sends every touch out as OSC over UDP, as 0..1 of the
screen. What a touch means is up to whatever's receiving. It also sends a heartbeat every
second and tells you when something's wrong.

All the OSC messages are in [OSC.md](OSC.md).

## Install

Grab the `.deb` from the
[releases](https://github.com/Fohdeesha/touch-to-osc/releases/latest). It works on Debian
11 to 13 and Ubuntu 22.04 and 24.04 (amd64). For anything else, see Building.

    sudo apt install ./touch-to-osc_*_amd64.deb

It runs as a service right away. Upgrading keeps your config, but restarts the service, so
do it when nobody's touching the screen.

## Setup

1. Find your screen:

       sudo touch-to-osc --list

   That prints a `[[device]]` block to paste for any screen it isn't reading yet.

2. Edit `/etc/touch-to-osc/touch-to-osc.toml`: put your screen's `match_usb` in the
   `[[device]]` block, and the IP of every machine that receives touches in `allowed_ips`.

3. Check it and restart:

       sudo touch-to-osc --check-config
       sudo systemctl restart touch-to-osc
       touch-to-osc --status

4. Run `touch-to-osc-watch --no-alive` and touch the corners. Top left should read about
   `0 0`, bottom right `1 1`. If not, see Lining up the touch panel.

## Config

Every setting is explained in [config.example.toml](config.example.toml) (also in
`/usr/share/touch-to-osc/`). If you break the config, the service keeps running on the last
good one and `--status` says why.

**Settings changed over OSC win over the config file**, until you edit that same setting in
the file and restart. `touch-to-osc --status` lists them. To go back to the config:

    touch-to-osc --send settings/forget device/screen/rotation    one setting
    touch-to-osc --send settings/forget device/screen             everything for one screen
    touch-to-osc --send settings/forget                           everything

`screen` here and below is your screen's `id` from the config.

## Lining up the touch panel

Keep `touch-to-osc-watch --no-alive` open and fix rotation and mirror first. They apply
right away and get saved:

    touch-to-osc --send device/screen/rotation 90     0, 90, 180 or 270, clockwise
    touch-to-osc --send device/screen/mirror x        x, y, xy, or "" for none

Touch the top right corner, it should read `1 0`:

| It reads | Try |
|---|---|
| `0 0` | mirror `x` |
| `1 1` | mirror `y` |
| `0 1` | rotation 180 |

If moving your finger right moves the reading up or down, try rotation 90 or 270.

Still a bit off? Calibrate it. An app can do that for you (see OSC.md), or by hand:

1. Clear the old one: `touch-to-osc --send device/screen/calibration`
2. Touch targets at 0.1 and 0.9 on each axis. Write down what x reads (`u1`, `u2`) and what
   y reads (`v1`, `v2`).
3. Work it out and send it:

       a = 0.8 / (u2 - u1)    c = 0.1 - a * u1
       e = 0.8 / (v2 - v1)    f = 0.1 - e * v1

       touch-to-osc --send device/screen/calibration <a> 0 <c> 0 <e> <f>

## Several screens

Use one `[[device]]` block per screen. If two are the same model, set `match_port` on both.
It goes by the USB socket, so label your cables.

Not sure which is which? Run `touch-to-osc --send identify 30`, touch one, and
`touch-to-osc-watch` names it.

## USB recovery

Bad cables and extenders can leave a screen plugged in but dead. When that lasts 10 s, the
daemon resets the USB hub it's on. It tries 5 times, then gives up until you replug it.

It won't do that if something else is on the same hub, since that would drop too.
`sudo touch-to-osc --list` shows what's on there. Give the screen its own hub, or reset it
anyway with `touch-to-osc --send device/screen/usb_reset`. `usb_recovery = false` turns the
automatic part off.

## Troubleshooting

Start with `touch-to-osc --status`, it says what's wrong and what to do. The log is in
`journalctl -u touch-to-osc`.

| Problem | Fix |
|---|---|
| `may not send commands here` | add that machine's IP to `allowed_ips` |
| A config edit does nothing | `sudo systemctl restart touch-to-osc` |
| It doesn't do what the config says | it was changed over OSC, see Config |
| A finger held still lets go by itself | set `silence_ms = 0` |
| Two screens swapped | set `match_port` on each |
| An app's settings do nothing | turn off its OSC feedback, it's sending everything back |
| `cannot listen` in the log | something else uses that port, or the `listen` address is wrong |
| `--dump` says the screen is held | stop the service first |

## Command line

    touch-to-osc --list [--all]               show the touchscreens
    touch-to-osc --list --touch               touch a new screen to find out which one it is
    touch-to-osc --check-config[=FILE]        check the config
    touch-to-osc --status                     how the service is doing
    touch-to-osc --send ADDRESS [VALUE...]    send it a command
    touch-to-osc --dump[=ID]                  print a screen's touches
    touch-to-osc-watch [--target IP:9480]     watch everything live

## OSC in short

Send this from your receiver every few seconds:

    /touch/subscribe  i port

Or skip that and add a `[[destination]]` to the config. Either way you get:

    /touch/screen/down    i contact  f x  f y  i frame  h t_us
    /touch/screen/move    i contact  f x  f y  i frame  h t_us
    /touch/screen/up      i contact  f x  f y  i frame  h t_us
    /touch/screen/cancel  i contact  s reason  i frame  h t_us
    /touch/alive ...      every second

Every touch ends with one `up` or `cancel`. A `cancel` is never a tap. If the alives stop
for 3 s or their `run` changes, let go of everything. If your OSC library can't read `h`
(64-bit ints), ask for `plain`. [OSC.md](OSC.md) has the rest.

## Building

    sudo apt install build-essential cmake ninja-build pkg-config libevdev-dev
    scripts/build-deb.sh

The `.deb` ends up in `build-deb/`. Not on Debian or Ubuntu? `sudo scripts/install.sh`
installs it without a package.

To run the tests:

    cmake -B build -G Ninja && ninja -C build
    build/tto_tests                            unit tests
    sudo python3 tests/e2e/run.py              the whole thing, with virtual screens
    sudo python3 tests/hw/usb_recovery.py      USB recovery on a real screen (it drops a few times)

## License

GPL-3.0, see LICENSE.
