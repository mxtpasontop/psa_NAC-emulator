#!/bin/sh
# Live session bridge, run on the serial console by tools/live.py after the
# native HMI has been started with /tmp/nac/live present.
# Output: each newly presented or hidden window as "NAC_LIVE_BEGIN <app>.<id>",
#         gzip+base64 of the EGL bridge's window file (NACW1 header, then
#         RGBA), "NAC_LIVE_END"; log tails as "NAC_LIVE_LOG <app>" ...
#         "NAC_LIVE_LOG_END".
# Input:  one command per line:
#         d|m <app> <x> <y>, u <app>   touch for nac-touchd (window-local)
#         w <app> <id>                 window that receives the next press
#         l <app>                      tail of /tmp/nac-hmi-<app>.log
#                                      ("units": systemd stand-in log)
#         f <app>                      whole log, as "NAC_LIVE_FILE_BEGIN <app>",
#                                      gzip+base64, "NAC_LIVE_FILE_END"
#         k <descriptor>               hardware key for the master (nac-key), sent
#                                      as the internal application; log: "keys"
#         q                            end the bridge
stty -echo 2>/dev/null
# Nothing else may write to the console while frames stream: stop the master
# log follower from hmi-start.sh and keep kernel messages off the console.
kill "$(cat /tmp/nac-hmi-tail.pid 2>/dev/null)" 2>/dev/null
dmesg -n 1 2>/dev/null
echo NAC_LIVE_STREAM_BEGIN
(
    while :; do
        sent=0
        # Log requests are answered here so that nothing else writes to the
        # console in the middle of a frame transfer.
        if [ -f /tmp/nac-live-logreq ]; then
            app=$(cat /tmp/nac-live-logreq)
            rm -f /tmp/nac-live-logreq
            echo "NAC_LIVE_LOG $app"
            if [ "$app" = units ]; then
                cat /tmp/nac-hmi-unitd.log /tmp/nac-unit-start.log 2>/dev/null | tail -n 40
            else
                grep -v -E 'inotify_add_watch|ZoneMonitor::snapshot|ZoneSpy::sltZonesChanged|UiKitPlugin::registerTypes' \
                    "/tmp/nac-hmi-$app.log" 2>/dev/null | tail -n 40
            fi
            echo "NAC_LIVE_LOG_END"
        fi
        # Whole-log requests ("f <app>"): gzip+base64, saved by the host.
        if [ -f /tmp/nac-live-filereq ]; then
            app=$(cat /tmp/nac-live-filereq)
            rm -f /tmp/nac-live-filereq
            if [ "$app" = units ]; then source=/tmp/nac-unit-start.log; else source=/tmp/nac-hmi-$app.log; fi
            echo "NAC_LIVE_FILE_BEGIN $app"
            gzip -1 -c "$source" 2>/dev/null | base64
            echo "NAC_LIVE_FILE_END"
        fi
        for file in /tmp/nac-live/*.w; do
            [ -f "$file" ] || continue
            layer=${file##*/}
            if mv "$file" /tmp/nac-live-send 2>/dev/null; then
                echo "NAC_LIVE_BEGIN ${layer%.w}"
                gzip -1 -c /tmp/nac-live-send | base64
                echo "NAC_LIVE_END"
                sent=1
            fi
        done
        [ "$sent" = 1 ] || usleep 200000 2>/dev/null || sleep 1
    done
) &
streamer=$!
# NavigationApp runs from boot on the unit (navapp.service, WantedBy=
# unfocussed.target, StartMode=autostart), so the master never boosts it and
# a Nav press waits for it to register INFO_FMUX_NAV. Start it here, after the
# runup, through the unit handler (unit Environment=, WorkingDirectory=).
# The map engine units (genkit, navkit) need /media/datastore_rw/nav/navengine
# and stay off. NAC_LIVE_NO_NAV=1 disables this.
if [ -z "$NAC_LIVE_NO_NAV" ] && [ -f /tmp/nac/unit-start.sh ]; then
    (sleep 60; /bin/sh /tmp/nac/unit-start.sh navapp.service </dev/null >>/tmp/nac-unit-start.log 2>&1) &
fi
while read -r line; do
    [ "$line" = q ] && break
    case "$line" in
        [dmu]\ *) echo "$line" >/tmp/nac-touch.fifo ;;
        w\ *)
            set -- $line
            case "$2" in ''|*[!a-z]*) continue ;; esac
            case "$3" in ''|*[!0-9]*) continue ;; esac
            echo "$3" >"/tmp/nac-live/$2.target" ;;
        l\ *) case "${line#l }" in ''|*[!a-z]*) ;; *) echo "${line#l }" >/tmp/nac-live-logreq ;; esac ;;
        f\ *) case "${line#f }" in ''|*[!a-z]*) ;; *) echo "${line#f }" >/tmp/nac-live-filereq ;; esac ;;
        k\ *)
            descriptor=${line#k }
            case "$descriptor" in ''|*[!0-9]*) continue ;; esac
            # The internal application's broker id is "-<pid>-1".
            pid=$(grep -o 'allocateBroker( "HMI InternalApp-[0-9]*' /tmp/nac-hmi-master.log 2>/dev/null |
                  tail -n 1 | grep -o '[0-9]*$')
            [ -n "$pid" ] || { echo "NAC_KEY_NO_CLIENT $descriptor" >>/tmp/nac-hmi-keys.log; continue; }
            DBUS_SYSTEM_BUS_ADDRESS=unix:path=/run/dbus/system_bus_socket \
                /tmp/nac/nac-key "-$pid-1" "$descriptor" >>/tmp/nac-hmi-keys.log 2>&1 & ;;
    esac
done
kill "$streamer" 2>/dev/null
stty echo 2>/dev/null
echo NAC_LIVE_STREAM_END
