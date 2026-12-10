#!/bin/sh
# Handler for nac-unitd: what systemd plus the LUC manager would start for one
# StartUnit request. Usage: unit-start.sh <unit>
#
#  - luc@<config>.service: read /lib/systemd/system/cgroups/config/<config> as
#    luc-manager.sh does. Lines "<unit>.service: start[,boost]" name units to
#    start; configs that are shell code (request_luc ...) are run with a
#    request_luc that recurses here.
#  - <name>.service: start it if it is a Qt application unit
#    (ExecStart=... -platform wayland), with nac_start_app.
#
# Only HMI applications are started. Background configs (focussed, unfocussed,
# events, audio sources) and non-application units (media servers, Bluetooth
# stacks...) are logged and skipped: the emulator has no hardware behind them,
# and under TCG each extra process slows the HMI down.
. /tmp/nac/nac-apps.sh
config_dir=/lib/systemd/system/cgroups/config
depth=${NAC_UNIT_DEPTH:-0}

app_name() {
    case "$1" in
        ovip-sys-hmi-systemapp.service) echo sysapp ;;
        ovip-sys-hmi-settings.service) echo settings ;;
        navapp.service) echo nav ;;
        *) echo "$1" | sed -e 's/\.service$//' -e 's/^ovip-sys-//' -e 's/^hmi-//' -e 's/^conn-//' \
                           -e 's/^veh-//' -e 's/-app$//' -e 's/[^a-z]//g' ;;
    esac
}

start_unit() {
    unit=$1
    case "$unit" in
        ovip-sys-hmi-uifwk*|ovip-sys-hmi-start-luc.service)
            echo "NAC_UNIT_RUNNING=$unit"; return 0 ;;
    esac
    file=
    for directory in /etc/systemd/system /lib/systemd/system; do
        [ -f "$directory/$unit" ] && { file=$directory/$unit; break; }
    done
    exec_line=$( [ -n "$file" ] && grep -m 1 '^ExecStart=' "$file")
    case "$exec_line" in
        *" -platform wayland"*) ;;
        *) echo "NAC_UNIT_SKIPPED=$unit (not an HMI application)"; return 0 ;;
    esac
    binary=${exec_line#ExecStart=}
    binary=${binary%% *}
    name=$(app_name "$unit")
    if [ -z "$name" ] || [ ! -x "$binary" ]; then
        echo "NAC_UNIT_SKIPPED=$unit (no binary $binary)"
        return 0
    fi
    # The unit's Environment= and WorkingDirectory= as systemd applies them
    # (plain NAME=value words in these units; quotes are dropped).
    environment=$(sed -n 's/^Environment=//p' "$file" | tr -d '"' | tr '\n' ' ')
    directory=$(sed -n 's/^WorkingDirectory=//p' "$file" | head -n 1)
    echo "NAC_UNIT_APP=$unit name=$name binary=$binary env=$environment"
    (
        [ -n "$directory" ] && cd "$directory" 2>/dev/null
        NAC_APP_ENV=$environment nac_start_app "$name" "$binary"
    )
}

luc_config() {
    config=${1##*/}
    case "$config" in
        focussed|unfocussed*|event-*|audio-*|udev-*|*[!A-Za-z0-9_.-]*)
            echo "NAC_UNIT_SKIPPED=luc@$config (background scenario)"; return 0 ;;
    esac
    path=$config_dir/$config
    # Hard keys without a luc config here: on the unit their applications are
    # already running (climate and drive are WantedBy=unfocussed.target), so
    # start the application the key belongs to (HK<flux>_PRESS<press>).
    if [ ! -f "$path" ]; then
        case "$config" in
            HK0_PRESS*) start_unit ovip-sys-veh-climate.service; return 0 ;;
            HK2_PRESS*) start_unit ovip-sys-veh-drive-app.service; return 0 ;;
            HK4_PRESS*) start_unit ovip-sys-conn-internet-app.service; return 0 ;;
            HK5_PRESS*) start_unit ovip-sys-hmi-settings.service; return 0 ;;
            HK6_PRESS*) start_unit ovip-sys-conn-phone-app.service; return 0 ;;
        esac
    fi
    if [ ! -f "$path" ]; then
        echo "NAC_UNIT_SKIPPED=luc@$config (no config)"
        return 0
    fi
    if grep -q request_luc "$path"; then
        [ "$depth" -lt 3 ] || { echo "NAC_UNIT_SKIPPED=luc@$config (nested too deep)"; return 0; }
        # Shell configs choose another config; DB_DIR state does not exist here,
        # so tests on it take their "no device" branch.
        NAC_UNIT_DEPTH=$((depth + 1)) DB_DIR=/tmp/nac-luc-db DB_PREFIX=luc_ \
            /bin/sh -c 'request_luc() { /bin/sh /tmp/nac/unit-start.sh "luc@${2##*/}.service"; }; . "$1"' \
            sh "$path" 2>/dev/null
        return 0
    fi
    grep -o '^[A-Za-z0-9_.@-]*\.service:' "$path" | while read -r entry; do
        start_unit "${entry%:}"
    done
}

unit=$1
echo "NAC_UNIT_REQUEST=$unit $(date +%T)"
case "$unit" in
    luc@*.service) config=${unit#luc@}; luc_config "${config%.service}" ;;
    *.service) start_unit "$unit" ;;
    *) echo "NAC_UNIT_SKIPPED=$unit (not a service)" ;;
esac
