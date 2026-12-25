# OSC interface (osc_api 7)

All UDP. Send commands and subscriptions to the daemon's `listen` port (9480). It sends from
other ports, so a firewall in front of a receiver has to let in UDP from its machine.
Addresses start with the prefix (`/touch`); each screen shows up by its config `id` (`screen`
below).

- Numbers you send can be `i`, `h`, `d` or a whole `f` (`T`/`F` = 1/0). Strings are ASCII.
- A message can have up to 256 arguments and 4096 characters in a string. Bundles work, up to
  4 deep; every message in one stands for itself and time tags are ignored. No address
  patterns: send one message per address.
- Later versions only add addresses and append arguments, so ignore what you don't know.
- Answers go to the IP and port a command came from (or the port it names), plus every port
  that IP holds a lease on. The long ones, to `status/send` and `describe`, only go to that
  one port.
- Don't send back what you get. Messages only the daemon sends (alives, touches, events and so
  on) are never answered, and while they come from you, your settings only count inside a
  `request`.

## Guarantees

- Every contact ends with exactly one `up` or `cancel`, sent by the daemon: unplugs, silent
  screens, resyncs, USB resets, stops and restarts all cancel what's down.
- Every second the contacts still down go out, so a lost `up` clears within a second.
- A finger already down when reading starts is never announced, unless the screen only
  reports it once it moves. A `cancel` is never a tap.
- Nothing creates a touch, and reading touches never waits on the network or the disk.
- If the reading of a screen with `silence_ms` on ever stops dead with contacts down, the
  daemon says so in an event, sends `bye` and exits so its service starts it again.
- One thing the daemon can't see: for screens the kernel handles as Windows 8 touch panels,
  the kernel itself lifts every finger 100 ms after the screen's last report. That arrives
  as an `up`, unless `silence_ms` is set below 100 so the cancel comes first.

## Touches

One bundle per screen frame that changed something, one message per changed contact:

    /touch/screen/down    i contact  f x  f y  i frame  h t_us
    /touch/screen/move    i contact  f x  f y  i frame  h t_us
    /touch/screen/up      i contact  f x  f y  i frame  h t_us
    /touch/screen/cancel  i contact  s reason  i frame  h t_us

- `contact` counts up from 1 per run and isn't reused (after 2147483647 it starts at 1 again).
- `x`, `y`: 0..1 of the display, top left `0 0`, after rotation, mirror and calibration.
  Where a picture sits on the screen is the receiver's job.
- `frame` numbers this screen's bundles from 1 per run; a gap means a lost bundle.
- `t_us`: Unix time in microseconds when the screen reported it.
- Cancel reasons: `device lost`, `device silent`, `device disabled`, `resync`, `palm`,
  `reconfigured`, `identifying`, `calibrating`, `stopping`, `restarting`.

## Leases and liveness

    /touch/hello [i port]                          -> /touch/here  s host  s version  i osc_api  i listen_port  i devices  i allowed
    /touch/subscribe  i port [i seconds] [s what]  -> /touch/subscribed  i port  i seconds  s what
    /touch/unsubscribe  i port                     -> /touch/unsubscribed  i port
    /touch/alive  i counter  i run  s version  s health  i devices_connected  i devices_configured  i contacts_active  i status_gen
    /touch/device/screen/active  i frame  i contact ...
    /touch/bye  i run

- `hello` answers any host, broadcast too; `allowed` says if that host may subscribe.
- Leases are per (IP, port), 1-60 s (10 default), 8 max. Renew every few seconds. They
  survive a `restart` with what they asked for, not a stop, and end when their host is taken
  off `allowed_ips`.
- `allowed_ips` goes by the sender's address, and anyone on your network can fake that. It
  keeps out mistakes, not attackers.
- `what`: `all` (default), `touches` or `status`, optionally plus `plain` ("touches plain").
  `plain` sends no `h` (touches without `t_us`, counts as `i`) for OSC libraries without
  64-bit ints.
- `alive` comes every second with one `active` per screen: the contacts down as of `frame`.
  With a lot of screens that takes more than one packet.
- A new lease or saved destination gets an `alive` before its first touch, always. `run` is
  random per start. `bye` comes on a clean stop or restart.

Receiver rules:

1. Track contacts by (run, device, contact).
2. Drop everything when `run` changes, alives stop for 3 s, on `bye`, or when the lease is
   lost.
3. On `active`, end held contacts on that screen that aren't listed and whose last frame is
   not above the list's `frame`.
4. Ignore `move`, `up` and `cancel` for a contact you don't hold: one whose `down` you never
   saw, or one that rule 2 or 3 already ended.
5. Only an `up` is a lift. Never treat a `cancel`, or a contact ended by rule 2 or 3, as a
   tap.
6. If `status_gen` skips, ask for `status/send` (only for leases that get the status).
7. Take packets only from the address the daemon's packets come from.

`tools/watch.py` (installed as `touch-to-osc-watch`) has rules 1 to 5 as a small class,
`Contacts`, to copy.

## Status

Sent in full on a new lease, on `status/send` and every 10 s, and each part again when it
changes. Each status bundle starts with `status_gen`.

    /touch/status_gen                      i
    /touch/osc_api                         i 7
    /touch/version                         s
    /touch/run                             i
    /touch/health                          s ok|warning|fault
    /touch/reasons                         s ...      what's wrong and what to do
    /touch/host                            s
    /touch/config                          s
    /touch/settings_file                   s
    /touch/listen                          s          settable (restart)
    /touch/prefix                          s          settable (restart)
    /touch/log_level                       s          settable
    /touch/allowed_ips                     s ...
    /touch/saved_destinations              s ...      "ip:port touches status plain", those that apply
    /touch/overrides                       s ...      settings saved over OSC
    /touch/devices                         s id ...
    /touch/unused_screens                  s ...      "port usb name"
    /touch/identify_s                      i
    /touch/device/screen/health            s ok|warning|fault
    /touch/device/screen/reasons           s ...
    /touch/device/screen/label             s          settable
    /touch/device/screen/enabled           i 0|1      settable
    /touch/device/screen/connected         i 0|1
    /touch/device/screen/state             s          below
    /touch/device/screen/reason            s
    /touch/device/screen/calibrate_s       i
    /touch/device/screen/match_usb         s          settable
    /touch/device/screen/match_serial      s          settable
    /touch/device/screen/match_port        s          settable
    /touch/device/screen/calibration       f a  f b  f c  f d  f e  f f    settable
    /touch/device/screen/grab              i 0|1      settable
    /touch/device/screen/usb_recovery      i 0|1      settable
    /touch/device/screen/usb_watched_port  s
    /touch/device/screen/usb_port_state    s
    /touch/device/screen/usb_resets        i
    /touch/device/screen/name              s
    /touch/device/screen/usb               s          "vvvv:pppp serial"
    /touch/device/screen/port              s
    /touch/device/screen/slots             i
    /touch/device/screen/size_mm           f w  f h   the panel's own, before rotation
    /touch/device/screen/rotation          i 0|90|180|270   settable
    /touch/device/screen/mirror            s ""|x|y|xy      settable
    /touch/device/screen/aspect            f          settable
    /touch/device/screen/silence_ms        i          settable
    /touch/device/screen/grabbed           i 0|1

A screen that's turned off (`enabled 0`) stays held, so nothing else on the machine acts on it.

`state`: `starting`, `ok`, `not connected`, `disabled`, `no permission`, `grab refused`,
`read error`, `not a touchscreen`, `restarting`, `identifying`, `calibrating`.

With every alive, to status receivers:

    /touch/uptime_s                    i
    /touch/device/screen/contacts      i
    /touch/device/screen/oldest_s      f          -1 when none
    /touch/device/screen/last_event_s  f          -1 never
    /touch/device/screen/last_loss_s   f          -1 never
    /touch/device/screen/last_gone_s   f          -1 still gone or never
    /touch/device/screen/rate_hz       f
    /touch/device/screen/latency_us    i p50  i p99
    /touch/device/screen/counts        h frames  h touches  h resyncs  h send_drops  h cancels  h losses
    /touch/subscribers                 s "ip:port seconds_left" ...
    /touch/destinations                s "ip:port ok|failing" ...

`fault` means an enabled screen isn't working or a USB reset failed. `warning` means
something needs a look. `reasons` says which.

## Events

    /touch/event  s kind  s text  s level  s device

`level` is `notice`, `warning` or `error`; `device` is "" when it's about no screen. Kinds:
`device`, `resync`, `grab`, `enabled`, `silence`, `usb`, `screens`, `identify`,
`calibrate`, `restart`, `settings`, `subscriber`, `send`.

## Identify and calibrate

    /touch/identify  i seconds                         1-60, 0 ends it
    -> /touch/identified  s device  s label  s usb_port  f x  f y

    /touch/device/screen/calibrate  i seconds            1-60, 0 ends it
    -> /touch/device/screen/calibration/touch  i contact  s down|up  f u  f v
    /touch/device/screen/calibration/fit  f x f y f u f v ...    3 to 16 points
    -> /touch/device/screen/calibration/fitted  f worst  f worst_mm

Both pause touches (cancelled `identifying` or `calibrating`) and end by themselves. The
results go to status receivers and to the host that asked. Every `down` gets its `up`, also
when the time runs out or the screen is unplugged. For calibration, show targets, collect
where each was touched (`u v`, uncalibrated), and send target and touch pairs to `fit`. The
daemon fits, applies and saves it, and refuses a fit that misses by more than 5% of the
screen. `worst_mm` is -1 when the screen doesn't report its size.

## Self-description

    /touch/describe [i port]   -> /touch/describe/item s json ...   then   /touch/describe/done i items   (2 a second per host)

One JSON object per setting, action and device, with its address, type, allowed values,
current and config values, and what a change does (`effect`: `live`, `cancels`, `reopens`,
`restart`). An action with `confirm` disrupts something, so ask first. Ask again when
`devices` or `overrides` changes.

## Commands

    /touch/request  i seq  s address  ...args   -> /touch/reply  i seq  s ok|refused  s note

Wrap any command in `request` to get exactly one reply; a repeated seq gets the same reply
without running again (the last 64 per host, for 30 s). One that restarts the daemon is
answered once the checks before it are done, a second or so. A bare command that's refused
gets `/touch/error  s address  s note`. A port of 0 or 1 counts as none, since buttons send
those.

    /touch/ping [i port]            -> /touch/pong i run
    /touch/status/send [i port]     -> the full status (5 a second per host)
    /touch/restart                  restart the daemon (leases are kept; 10 in a row, then one every 30 s)
    /touch/device/screen/usb_reset  reset the screen's USB hub now (one every 5 s)

Settings live at the address the status reports them on, and are saved:

    /touch/device/screen/label         s
    /touch/device/screen/enabled       i 0|1
    /touch/device/screen/rotation      i 0|90|180|270
    /touch/device/screen/mirror        s ""|x|y|xy
    /touch/device/screen/calibration   f a  f b  f c  f d  f e  f f   (none to remove it)
    /touch/device/screen/aspect        f          0 = from the device
    /touch/device/screen/silence_ms    i          0 or 50-10000
    /touch/device/screen/grab          i 0|1
    /touch/device/screen/match_usb     s
    /touch/device/screen/match_serial  s
    /touch/device/screen/match_port    s
    /touch/device/screen/usb_recovery  i 0|1
    /touch/log_level                   s
    /touch/allowed_ips/add             s ip
    /touch/allowed_ips/remove          s ip
    /touch/saved_destinations/add      s "ip:port" [i touches  i status  [i plain]]
    /touch/saved_destinations/remove   s "ip:port"
    /touch/devices/add                 s id  s match_usb  s match_port
    /touch/devices/remove              s id
    /touch/listen                      s "ip:port"
    /touch/prefix                      s
    /touch/settings/forget             [s name]   one, device/<id>, or all

`rotation`, `mirror` and `calibration` cancel the screen's contacts; `grab` and `match_*`
reopen it; `devices`, `listen` and `prefix` restart the daemon, and are refused when they
can't be saved first, or after 10 restarts in a row (see `restart`). A calibration is for one
rotation and mirror: change those and the reply says to do it again. `devices/remove` drops
the settings saved for that screen too. Hosts outside `allowed_ips` can only `hello`. Nothing
creates a touch.
