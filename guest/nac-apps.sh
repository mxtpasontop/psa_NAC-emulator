# Shared helpers for starting native processes. Sourced by hmi-start.sh,
# hmi-display-start.sh, overlay hooks and unit-start.sh.

start_native() {
    name=$1
    shift
    : >"/tmp/nac-hmi-$name.log" || return
    "$@" >>"/tmp/nac-hmi-$name.log" 2>&1 &
    echo $! >"/tmp/nac-hmi-$name.pid"
}

. /tmp/nac/software-display.sh

# Live session (/tmp/nac/live): the touch device and live-frame prefix of an
# app, as environment assignments for env(1). Devices for apps started after
# boot are created on demand by nac-touchd ("n <name>").
nac_touch_device() {
    [ -f "/tmp/nac-touch-$1.dev" ] && return 0
    [ -p /tmp/nac-touch.fifo ] || return 1
    echo "n $1" >/tmp/nac-touch.fifo
    for attempt in $(seq 1 20); do
        for event in /sys/class/input/event*; do
            if [ "$(cat "$event/device/name" 2>/dev/null)" = "nac-touch-$1" ]; then
                echo "/dev/input/${event##*/}" >"/tmp/nac-touch-$1.dev"
                return 0
            fi
        done
        sleep 1
    done
    return 1
}

nac_live_env() {
    [ -f /tmp/nac/live ] || return 0
    nac_touch_device "$1"
    device=$(cat "/tmp/nac-touch-$1.dev" 2>/dev/null)
    [ -n "$device" ] && printf 'QT_QPA_GENERIC_PLUGINS=evdevtouch:%s ' "$device"
    printf 'NAC_EGL_LIVE=/tmp/nac-live/%s' "$1"
}

# Start a native application the way its unit does (same environment), with
# minimalegl and the capture bridge in place of Wayland. Each name starts once.
# NAC_APP_ENV: the unit's own Environment= words (NAME=value ...), which
# override the defaults above (e.g. QML2_IMPORT_PATH=.../Wave2 for Climate).
nac_start_app() {
    name=$1
    shift
    mkdir -p /tmp/nac-apps
    if ! mkdir "/tmp/nac-apps/$name" 2>/dev/null; then
        echo "NAC_APP_ALREADY_STARTED=$name"
        return 0
    fi
    start_native "$name" software_display /bin/busybox env \
        QML2_IMPORT_PATH=/usr/lib/qt5/qml/Wave1 \
        QT_PLUGIN_PATH=/usr/lib/ovip/AppFwk/Core:/usr/lib/ovip/AppFwk/Domains:/usr/lib/ovip/UIFramework \
        HOME=/home/root XDG_RUNTIME_DIR=/tmp $NAC_APP_ENV QSG_RENDER_LOOP=basic \
        NAC_EGL_CAPTURE=/tmp/nac-$name.ppm NAC_EGL_CAPTURE_FIRST_VISIBLE=/tmp/nac-$name-first.ppm \
        NAC_EGL_CAPTURE_SERIES=/tmp/nac-series-$name \
        NAC_QT_NATIVE_INTERFACE_FALLBACK=1 $(nac_live_env "$name") LD_PRELOAD=/tmp/nac/libNacEglBridge.so \
        "$@" -platform minimalegl
    echo "NAC_APP_STARTED=$name"
}
