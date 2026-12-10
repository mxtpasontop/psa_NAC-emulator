#!/bin/sh
# Load native services first, with their original libraries and an offscreen QPA.
. /tmp/nac/hmi-start.sh
if [ -f /tmp/nac/assets/pixel-universe.tar.gz ]; then
    # Full Pixel icons, ambiances and the active carline (prepare_render.py
    # --pixel-universe). Remove the archive copy afterwards to free guest RAM.
    tar -xzf /tmp/nac/assets/pixel-universe.tar.gz -C / || exit 1
    rm -f /tmp/nac/assets/pixel-universe.tar.gz
    echo NAC_PIXEL_UNIVERSE_READY
fi
if [ -f /tmp/nac/assets/pixel-startup.tar.gz ]; then
    tar -xzf /tmp/nac/assets/pixel-startup.tar.gz -C / || exit 1
    /usr/bin/ovip/UIFwkLinker/UIFwkLinker -f /usr/share/ovip/UIFwkLinker/hmi-symlink-config.ini \
        >/tmp/nac-linker.log 2>&1 || { cat /tmp/nac-linker.log; exit 1; }
    echo NAC_PIXEL_STARTUP_READY
fi
start_native surface /usr/bin/ovip/UIFramework/ZoneManagement/SurfaceManager
. /tmp/nac/software-display.sh
if ! start_software_display; then
    echo NAC_HMI_DISPLAY_XVFB_FAILED
    cat /tmp/nac-xvfb.log
    exit 1
fi

# Live session (opt-in, overlay ships /tmp/nac/live): one virtual touchscreen per
# app from the firmware's uinput and evdev modules, read by Qt's evdevtouch plugin,
# and every presented window published as RGBA under /tmp/nac-live for
# tools/live.py (nac_live_env in nac-apps.sh). /tmp/nac-zones receives each zone
# surface's zone and position from the console logger.
if [ -f /tmp/nac/live ]; then
    mkdir -p /tmp/nac-live /tmp/nac-zones
    # QEMU-visible display (patched QEMU + tools/dtb.py --lcdif): composite the
    # published windows into mxsfb's /dev/fb0 as well.
    if [ -f /tmp/nac/fbcomp ]; then
        if [ -c /dev/fb0 ]; then
            # Log name lets the live channel fetch it: "l fbcompd" / "f fbcompd".
            /tmp/nac/nac-fbcompd /tmp/nac-live /dev/fb0 >/tmp/nac-hmi-fbcompd.log 2>&1 &
            echo NAC_FBCOMPD_STARTED=$!
        else
            echo NAC_FBCOMPD_NO_FB0; dmesg | grep -i -E 'mxsfb|lcdif' | tail -n 5
        fi
    fi
    modprobe evdev && modprobe uinput || echo NAC_TOUCH_MODULES_FAILED
    rm -f /tmp/nac-touch.fifo && mkfifo /tmp/nac-touch.fifo
    # Read-write open keeps the FIFO alive between host writers.
    /tmp/nac/nac-touchd hmi radio sysapp <>/tmp/nac-touch.fifo >/tmp/nac-touchd.log 2>&1 &
    for attempt in $(seq 1 20); do
        grep -q NAC_TOUCH_READY /tmp/nac-touchd.log 2>/dev/null && break
        sleep 1
    done
    sleep 1
    for event in /sys/class/input/event*; do
        name=$(cat "$event/device/name" 2>/dev/null)
        case "$name" in nac-touch-*) echo "/dev/input/${event##*/}" >"/tmp/nac-touch-${name#nac-touch-}.dev" ;; esac
    done
    cat /tmp/nac-touchd.log
    ls /tmp/nac-touch-*.dev 2>/dev/null
    echo NAC_LIVE_READY
fi

# The Internet group crashes during QML initialization when the corresponding
# service is absent. The Connection Manager group intermittently aborts while its
# QML load waits on the loader thread (HMIUtils backtrace, exit 134), more often
# under host CPU load. Keep the rest of the native groups in this offline probe.
mkdir -p /tmp/nac-disabled-groups || exit 1
for plugin in /usr/lib/ovip/GroupsPlugins/libInternetHMIGroupPlugin.so* \
              /usr/lib/ovip/GroupsPlugins/libConnectionManagerHMIGroupPlugin.so*; do
    [ -e "$plugin" ] || [ -L "$plugin" ] || continue
    mv "$plugin" /tmp/nac-disabled-groups/ || exit 1
done

# Let the serial shell return while the master is still starting. The host
# owns the observation deadline and shuts down the whole guest afterward.
(
    for attempt in $(seq 1 1200); do
        if dbus-send --system --print-reply --reply-timeout=2000 --dest=org.freedesktop.DBus /org/freedesktop/DBus org.freedesktop.DBus.NameHasOwner string:org.ovip.uifwk | grep -q 'boolean true'; then
            echo NAC_HMI_DISPLAY_LAUNCH
            software_display /bin/busybox env QT_QPA_PLATFORM=minimalegl QSG_RENDER_LOOP=basic OVIP_UIFWK_WELCOME_ANIMATION=0 \
                NAC_EGL_CAPTURE=/tmp/nac-hmi-display.ppm NAC_EGL_CAPTURE_FIRST_VISIBLE=/tmp/nac-hmi-first.ppm \
                NAC_EGL_CAPTURE_SERIES=/tmp/nac-series-hmi \
                NAC_QT_NATIVE_INTERFACE_FALLBACK=1 $(nac_live_env hmi) \
                LD_PRELOAD=/tmp/nac/libNacEglBridge.so \
                /usr/bin/ovip/HMIInternalApplication/HMIInternalApplication -platform minimalegl
            echo "NAC_HMI_DISPLAY_EXIT=$?"
            exit
        fi
        sleep 1
    done
    echo NAC_HMI_DISPLAY_MASTER_TIMEOUT
) >/tmp/nac-hmi-display.log 2>&1 &
if [ "$NAC_HMI_DISPLAY_ON" = 1 ]; then
    (
        # Let the original welcome scene present before changing the guest lifecycle state.
        for attempt in $(seq 1 1200); do
            if [ -f /tmp/nac-hmi-first.ppm ]; then
                # Optional experiment hook, e.g. starting the last-user-context app,
                # which must report alive before the internal app's runup completes.
                if [ -f /tmp/nac/before-display-on.sh ]; then
                    echo NAC_BEFORE_DISPLAY_ON_BEGIN
                    . /tmp/nac/before-display-on.sh
                    echo NAC_BEFORE_DISPLAY_ON_END
                fi
                response=$(dbus-send --system --print-reply --reply-timeout=5000 \
                    --dest=org.genivi.NodeStateManager /org/genivi/NodeStateManager/Consumer \
                    org.genivi.NodeStateManager.Consumer.SetSessionState \
                    string:ProductLcSession string:nac-emulator int32:1 int32:32)
                printf '%s\n' "$response"
                if printf '%s\n' "$response" | grep -Eq '^[[:space:]]+int32 1$'; then
                    echo NAC_HMI_DISPLAY_ON_ACCEPTED
                fi
                # Optional experiment hook, e.g. starting lifecycle apps after display-on.
                if [ -f /tmp/nac/after-display-on.sh ]; then
                    echo NAC_AFTER_DISPLAY_ON_BEGIN
                    . /tmp/nac/after-display-on.sh
                    echo NAC_AFTER_DISPLAY_ON_END
                fi
                exit
            fi
            sleep 1
        done
        echo NAC_HMI_DISPLAY_ON_WAIT_TIMEOUT
    ) >/tmp/nac-hmi-display-on.log 2>&1 &
fi
echo NAC_HMI_DISPLAY_START_END
