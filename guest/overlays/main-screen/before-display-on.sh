# Experiment: start the last-user-context (LUC) app the way systemd does on a real
# unit, before display-on. Sourced by hmi-display-start.sh once the welcome frame
# is visible; start_native and software_display are already defined there.
#
# HMIMaster::notifyAlive only starts the LUC app (startLUCApp ->
# notifyShowMainScreen) while the internal app's runup is not yet complete, and
# runup completes right after display-on. The factory LUC app (no LastAppId
# stored) is ovip-sys-radio-app.service, so Radio must report alive first.

# nac_start_app (guest/nac-apps.sh) uses the firmware units' environment, with
# minimalegl and the capture bridge in place of wayland.
nac_start_app radio /usr/bin/ovip/Radio/RadioApp

# The master logs this once Radio's broker session reports alive (needs the
# qt-log-keep shim, which this overlay enables).
for attempt in $(seq 1 900); do
    grep -q 'notifyAlive( "ovip-sys-radio-app.service"' /tmp/nac-hmi-master.log 2>/dev/null && break
    sleep 1
done
echo "NAC_LUC_ALIVE_SEEN=$(grep -c 'notifyAlive( "ovip-sys-radio-app.service"' /tmp/nac-hmi-master.log 2>/dev/null)"
grep -E 'HMIMaster::notifyAlive|startLUCApp|notifyShowMainScreen|LUC delay' /tmp/nac-hmi-master.log 2>/dev/null | tail -n 10

nac_start_app sysapp /usr/bin/ovip/SSWHmi/HMISystemApplication
