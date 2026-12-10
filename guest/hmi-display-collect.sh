#!/bin/sh
. /tmp/nac/hmi-collect.sh surface
echo NAC_HMI_DISPLAY_LOG_BEGIN
cat /tmp/nac-xvfb.log
if [ -f /tmp/nac-hmi-display-on.log ]; then
    cat /tmp/nac-hmi-display-on.log
fi
tail -n 100 /tmp/nac-hmi-display.log 2>/dev/null
grep -E '^NAC_HMI_DISPLAY_(LAUNCH|EXIT=|MASTER_TIMEOUT)|^NAC_QT_(PBUFFER_CREATED=|NATIVE_INTERFACE_FALLBACK)' \
    /tmp/nac-hmi-display.log 2>/dev/null
grep -E 'runup stage [0-9]|NAC_EGL_FIRST_VISIBLE_CAPTURED|Failed to get image from provider: image://animation' \
    /tmp/nac-hmi-display.log 2>/dev/null
echo
echo NAC_HMI_LIFECYCLE_BEGIN
# Main-screen handover: last-user-context start, runup, loading panel and black panel.
# Each log gets its own budget so a busy log cannot push another one out.
pattern='LUC|[Rr]unup|Internal application started|LastAppId|LastUserContext|StartUnit|RegisterWithLUC|MainScreen|StartSession|loadingPanel|LoadingPanel|ModuleIsCharging|BlackPanel|FallbackLUC|startApplication|registerApplication|HMIMaster::|ClientBroker|notifyAlive'
for log in master framework display; do
    file=/tmp/nac-hmi-$log.log
    [ "$log" = display ] && file=/tmp/nac-hmi-display.log
    echo "NAC_LIFECYCLE_LOG=$log"
    grep -E "$pattern" "$file" 2>/dev/null | grep -v 'getBlackPanelRequest' | tail -n 80
done
for name in $(ls /tmp/nac-hmi-*.pid 2>/dev/null | sed 's#.*/nac-hmi-\(.*\)\.pid#\1#'); do
    case " dlt nsm pas framework master surface " in *" $name "*) continue ;; esac
    echo "NAC_EXTRA_PROCESS=$name"
    pid=$(cat "/tmp/nac-hmi-$name.pid" 2>/dev/null)
    if [ -n "$pid" ] && [ -r "/proc/$pid/status" ]; then grep -E '^(Name|State):' "/proc/$pid/status"; else echo NAC_HMI_PROCESS_EXITED; fi
    tail -n 40 "/tmp/nac-hmi-$name.log" 2>/dev/null
done
# Where is each master thread blocked? (tid == pid is the Qt main thread)
pid=$(cat /tmp/nac-hmi-master.pid 2>/dev/null)
if [ -n "$pid" ] && [ -d "/proc/$pid/task" ]; then
    echo "NAC_MASTER_THREADS pid=$pid"
    for task in /proc/$pid/task/*; do
        echo "tid=${task##*/} comm=$(cat $task/comm 2>/dev/null) wchan=$(cat $task/wchan 2>/dev/null) syscall=$(cat $task/syscall 2>/dev/null)"
    done
    ls -l /proc/$pid/fd 2>/dev/null | sed 's/^.* \([0-9]*\) -> /fd \1 -> /'
fi
echo NAC_HMI_MASTER_DLT
# Decode the daemon's offline trace (all apps). Keep the lifecycle-relevant lines.
ls -l /tmp/dltoffline /tmp/nac-dlt-trace.dlt 2>/dev/null
head -c 300 /tmp/nac-hmi-dltrecv.log 2>/dev/null; echo
for trace in /tmp/dltoffline/*.dlt /tmp/nac-dlt-trace.dlt; do
    [ -f "$trace" ] || continue
    dlt-convert -a "$trace" 2>/dev/null
done | grep -E 'LUC|[Rr]unup|MainScreen|StartSession|notifyAlive|Alive|Lifecycle|ControlService|register|HMIMaster|ClientBroker|LoadingPanel|BlackPanel|showInternalPanel|Fallback|sltHMIMasterInitialized|Before loop|DBus Service' \
    | grep -v -E 'inotify|ZoneMonitor|getBlackPanelRequest' | tail -n 150
# Full-log bundle (opt-in with the verbose DLT flag): every native log, the decoded
# DLT trace and the bus-name owners, as one tar.gz the host writes to logs/.
if [ -f /tmp/nac/dlt-verbose ]; then
    bundle=/tmp/nac-bundle
    mkdir -p $bundle
    for log in /tmp/nac-hmi-*.log /tmp/nac-xvfb.log; do
        [ -f "$log" ] && grep -v -E 'inotify_add_watch' "$log" >"$bundle/${log##*/}"
    done
    [ -s /tmp/nac-dlt-trace.dlt ] && dlt-convert -a /tmp/nac-dlt-trace.dlt 2>/dev/null >$bundle/dlt.txt
    {
        dbus-send --system --print-reply --dest=org.freedesktop.DBus / org.freedesktop.DBus.ListNames
        for name in org.ovip.uifwk org.ovip.uifwk.hmilc; do
            echo "OWNER $name"
            dbus-send --system --print-reply --dest=org.freedesktop.DBus / org.freedesktop.DBus.GetConnectionUnixProcessID string:$name
        done
        for path in / /Public/Broker; do
            echo "INTROSPECT org.ovip.uifwk $path"
            dbus-send --system --print-reply --reply-timeout=5000 --dest=org.ovip.uifwk $path org.freedesktop.DBus.Introspectable.Introspect
        done
        for pidfile in /tmp/nac-hmi-*.pid; do echo "$pidfile $(cat $pidfile)"; done
    } >$bundle/dbus.txt 2>&1
    echo NAC_BUNDLE_BEGIN
    tar -C $bundle -czf - . | base64
    echo NAC_BUNDLE_END
fi
echo NAC_HMI_MASTER_TAIL
grep -v -E 'inotify_add_watch|ZoneMonitor::snapshot|ZoneSpy::sltZonesChanged' /tmp/nac-hmi-master.log 2>/dev/null | tail -n 60
echo NAC_HMI_LIFECYCLE_END
echo NAC_HMI_DISPLAY_LOG_END
# Distinct frames per app, written by the EGL bridge as /tmp/nac-series-<app>-NN.ppm.
for series in /tmp/nac-series-*-[0-9][0-9].ppm; do
    [ -f "$series" ] || continue
    tag=$(basename "$series" .ppm | sed 's/^nac-series-//; s/-\([0-9][0-9]\)$/_\1/')
    echo "NAC_SERIES_${tag}_FRAME_BEGIN"
    gzip -c "$series" | base64
    echo "NAC_SERIES_${tag}_FRAME_END"
done
if [ -f /tmp/nac-hmi-first.ppm ] && ! cmp -s /tmp/nac-hmi-first.ppm /tmp/nac-hmi-display.ppm; then
    echo NAC_HMI_DISPLAY_FIRST_FRAME_BEGIN
    gzip -c /tmp/nac-hmi-first.ppm | base64
    echo NAC_HMI_DISPLAY_FIRST_FRAME_END
fi
if [ -f /tmp/nac-hmi-display.ppm ]; then
    echo NAC_HMI_DISPLAY_FRAME_BEGIN
    gzip -c /tmp/nac-hmi-display.ppm | base64
    echo NAC_HMI_DISPLAY_FRAME_END
fi
echo NAC_HMI_DISPLAY_END
