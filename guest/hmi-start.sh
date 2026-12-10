#!/bin/sh
# Observe native service startup without stopping at the master constructor.
export PATH=/bin:/sbin:/usr/bin:/usr/sbin
export HOME=/home/root XDG_RUNTIME_DIR=/tmp QT_QPA_PLATFORM=offscreen
export QT_PLUGIN_PATH=/usr/lib/ovip/AppFwk/Core:/usr/lib/ovip/AppFwk/Domains:/usr/lib/ovip/UIFramework
export DBUS_SYSTEM_BUS_ADDRESS=unix:path=/run/dbus/system_bus_socket
echo NAC_HMI_START_BEGIN
mount -t tmpfs tmpfs /var
mount -t tmpfs tmpfs /Data
mount -t tmpfs tmpfs /media
tar -xzf /tmp/nac/assets/readwrite-data.tar.gz -C / ./var
tar -xzf /tmp/nac/assets/ui-app-data-resource.tar.gz -C / ./media
mkdir -p /run/dbus /tmp/dltoffline /run/systemd/system /dev/shm
# Live session: the console logger records zone surfaces from the first log line.
[ -f /tmp/nac/live ] && mkdir -p /tmp/nac-live /tmp/nac-zones
mount -t tmpfs tmpfs /dev/shm
mount --bind /tmp/nac/logger /usr/lib/ovip/OVIPLogger/backends
dbus-daemon --session --fork --address="$DBUS_SYSTEM_BUS_ADDRESS"
/tmp/nac/qt-probe -platform offscreen
echo HMI_QT_PROBE_STATUS=$?
. /tmp/nac/nac-apps.sh
wait_for_bus_name() {
    for attempt in $(seq 1 50); do
        if dbus-send --system --print-reply --reply-timeout=2000 --dest=org.freedesktop.DBus \
            /org/freedesktop/DBus org.freedesktop.DBus.NameHasOwner "string:$1" | grep -q 'boolean true'; then
            return 0
        fi
        sleep 1
    done
    echo "NAC_SERVICE_TIMEOUT=$1"
    return 1
}
# The OEM daemon expects a systemd watchdog period; without one its timer fd
# remains invalid and it spins while flooding the log. No watchdog reply is faked.
# Opt-in (overlay ships /tmp/nac/dlt-verbose): raise every DLT context to verbose
# so Qt debug messages that libModuleTracer routes into DLT are kept. The firmware
# dlt.conf already writes an offline trace to /tmp/dltoffline; the collector
# decodes it with the firmware's dlt-convert.
if [ -f /tmp/nac/dlt-verbose ]; then
    { cat /etc/dlt.conf; echo 'ContextLogLevel = 6'; echo 'ContextTraceStatus = 1'; } >/tmp/nac-dlt.conf
    start_native dlt /bin/busybox env WATCHDOG_USEC=20000000 /usr/bin/dlt-daemon -c /tmp/nac-dlt.conf
    # Record everything the daemon forwards; dlt-receive writes the raw stream itself.
    ifconfig lo 127.0.0.1 up 2>/dev/null
    sleep 2
    start_native dltrecv /usr/bin/dlt-receive -o /tmp/nac-dlt-trace.dlt 127.0.0.1
    echo NAC_DLT_VERBOSE=1
else
    start_native dlt /bin/busybox env WATCHDOG_USEC=20000000 /usr/bin/dlt-daemon
fi
start_native nsm /usr/bin/NodeStateManager
# PAS exits unless it can register as an NSM shutdown client during startup.
if wait_for_bus_name org.genivi.NodeStateManager; then
    mkdir -p /Data/mnt-wt /Data/mnt-rd
    start_native pas /bin/busybox env WATCHDOG_USEC=60000000 /usr/bin/pers_admin_svc
    wait_for_bus_name org.genivi.persistence.admin
fi
start_native framework /usr/bin/ovip/AppFwk/ApplicationFwkCore
# Opt-in (overlay ships /tmp/nac/unitd): answer the master's systemd StartUnit
# requests (soft keys that open other apps) through guest/unit-start.sh. The
# master's QDBusInterface checks the service when it is created, so this must
# own its name before the master starts.
if [ -f /tmp/nac/unitd ]; then
    start_native unitd /tmp/nac/nac-unitd /tmp/nac/unit-start.sh
    wait_for_bus_name org.freedesktop.systemd1 && echo NAC_UNITD_STARTED=1
fi
# Vehicle SensorFramework stand-in (guest-src/sensord.c): Drive and Climate
# check once, at start-up, that com.contiautomotive.sensor is on the bus.
if [ -x /tmp/nac/nac-sensord ]; then
    start_native sensord /tmp/nac/nac-sensord
    wait_for_bus_name com.contiautomotive.sensor && echo NAC_SENSORD_STARTED=1
fi
# Tuner stand-in (guest-src/radiod.c): RadioApp's tuner and audio trackers
# check their bus names when the service plugins load, so own them first.
if [ -x /tmp/nac/nac-radiod ]; then
    start_native radiod /tmp/nac/nac-radiod
    wait_for_bus_name com.continental_corporation.DBus.radioservices.RadioMessageService && echo NAC_RADIOD_STARTED=1
fi
# Opt-in (overlay ships /tmp/nac/qt-log-keep): keep the master's console Qt handler
# so its HMIMaster/ClientBroker debug lines are not swallowed by libModuleTracer.
# Opt-in (overlay ships /tmp/nac/luc-timeout): give the last-user-context app
# 30 minutes instead of 100 s to show its main screen (guest-src/master_timing.c).
master_preload=
if [ -f /tmp/nac/qt-log-keep ]; then
    master_preload=/tmp/nac/libNacQtLogKeep.so
    echo NAC_QT_LOG_KEEP=1
fi
if [ -f /tmp/nac/luc-timeout ]; then
    master_preload="$master_preload${master_preload:+:}/tmp/nac/libNacMasterTiming.so"
    echo NAC_LUC_TIMEOUT_SHIM=1
fi
if [ -n "$master_preload" ]; then
    start_native master /bin/busybox env LD_PRELOAD="$master_preload" \
        /usr/bin/ovip/UIFwkMasterProcess/UIFwkMasterProcess -platform offscreen
else
    start_native master /usr/bin/ovip/UIFwkMasterProcess/UIFwkMasterProcess -platform offscreen
fi
# Stream the native log during the host's observation window.
tail -n +1 -f /tmp/nac-hmi-master.log &
echo $! >/tmp/nac-hmi-tail.pid
echo NAC_HMI_START_END
