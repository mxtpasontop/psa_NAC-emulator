#!/bin/sh
export PATH=/bin:/sbin:/usr/bin:/usr/sbin
export XDG_RUNTIME_DIR=/tmp
. /tmp/nac/software-display.sh
echo NAC_RENDER_DIAG_BEGIN
if ! start_software_display; then
    cat /tmp/nac-xvfb.log
    exit 1
fi
trap 'kill "$xvfb_pid" 2>/dev/null' EXIT
software_display /tmp/nac/egl-probe
result=$?
cat /tmp/nac-xvfb.log
echo EGL_PROBE_STATUS=$result
if [ "$result" -eq 0 ]; then
    echo NAC_FRAME_BEGIN
    base64 /tmp/nac-render.ppm
    echo NAC_FRAME_END
    echo NAC_SWAP_CAPTURE_PROBE
    software_display /bin/busybox env NAC_EGL_CAPTURE=/tmp/nac-swap-render.ppm LD_PRELOAD=/tmp/nac/libNacEglBridge.so /tmp/nac/qt-render-probe -platform minimalegl
    qt_result=$?
    echo QT_RENDER_PROBE_STATUS=$qt_result
    if [ "$qt_result" -eq 0 ]; then
        echo NAC_QT_FRAME_BEGIN
        gzip -c /tmp/nac-qt-render.ppm | base64
        echo NAC_QT_FRAME_END
        if [ -f /tmp/nac-swap-render.ppm ]; then
            echo NAC_SWAP_FRAME_BEGIN
            gzip -c /tmp/nac-swap-render.ppm | base64
            echo NAC_SWAP_FRAME_END
        fi
    fi
fi
if [ -x /tmp/nac/qt-quick-probe ]; then
    echo NAC_QT_QUICK_PROBE
    software_display /bin/busybox env QSG_RENDER_LOOP=basic QML2_IMPORT_PATH=/usr/lib/qt5/qml \
        NAC_EGL_CAPTURE=/tmp/nac-qt-quick.ppm NAC_QT_NATIVE_INTERFACE_FALLBACK=1 \
        LD_PRELOAD=/tmp/nac/libNacEglBridge.so /tmp/nac/qt-quick-probe -platform minimalegl
    echo QT_QUICK_PROBE_STATUS=$?
    if [ -f /tmp/nac-qt-quick.ppm ]; then
        echo NAC_QT_QUICK_FRAME_BEGIN
        gzip -c /tmp/nac-qt-quick.ppm | base64
        echo NAC_QT_QUICK_FRAME_END
    fi
fi
echo NAC_RENDER_DIAG_END
