#include "runtime.h"

/* A Qt Quick scene with known rectangle colors and visible text. */
static const char scene[] =
    "import QtQuick 2.5\n"
    "import QtQuick.Window 2.2\n"
    "Window {\n"
    "    width: 800; height: 480; visible: true; color: '#102040'\n"
    "    Rectangle { x: 80; y: 200; width: 280; height: 200; color: '#d03030' }\n"
    "    Rectangle { x: 440; y: 200; width: 280; height: 200; color: '#30d060' }\n"
    "    Text { x: 100; y: 72; text: 'Qt Quick rendering'; color: 'white'; font.pixelSize: 44 }\n"
    "}\n";

int main(int argc, char **argv) {
    void *gui = dlopen("libQt5Gui.so.5", RTLD_NOW | RTLD_GLOBAL);
    void *qml = dlopen("libQt5Qml.so.5", RTLD_NOW | RTLD_GLOBAL);
    if (!gui || !qml) {
        fprintf(stderr, "Could not load firmware Qt: %s\n", dlerror());
        return 1;
    }
#define QT(library, result, name, symbol, args) result (*name) args = dlsym(library, symbol); \
    if (!name) { fprintf(stderr, "Qt ABI missing: %s\n", symbol); return 2; }
    QT(gui, void, app_ctor, "_ZN15QGuiApplicationC1ERiPPci", (void *, int *, char **, int));
    QT(gui, void, app_dtor, "_ZN15QGuiApplicationD1Ev", (void *));
    QT(gui, int, app_exec, "_ZN16QCoreApplication4execEv", (void));
    QT(gui, void, single_shot, "_ZN6QTimer10singleShotEiPK7QObjectPKc", (int, void *, const char *));
    QT(gui, void, bytes_ctor, "_ZN10QByteArrayC1EPKci", (void *, const char *, int));
    QT(gui, void, bytes_dtor, "_ZN10QByteArrayD1Ev", (void *));
    QT(gui, void, url_ctor, "_ZN4QUrlC1Ev", (void *));
    QT(gui, void, url_dtor, "_ZN4QUrlD1Ev", (void *));
    QT(qml, void, engine_ctor, "_ZN21QQmlApplicationEngineC1EP7QObject", (void *, void *));
    QT(qml, void, engine_dtor, "_ZN21QQmlApplicationEngineD1Ev", (void *));
    QT(qml, void, load_scene, "_ZN21QQmlApplicationEngine8loadDataERK10QByteArrayRK4QUrl",
       (void *, const void *, const void *));
#undef QT
    /* Qt owns the state of these ABI objects, as in the other firmware probes. */
    void *app = calloc(1, 65536), *engine = calloc(1, 65536);
    if (!app || !engine) return 3;
    void *bytes[8] = {0}, *url[8] = {0};
    app_ctor(app, &argc, argv, 0x050500);
    engine_ctor(engine, NULL);
    bytes_ctor(bytes, scene, sizeof(scene) - 1);
    url_ctor(url);
    load_scene(engine, bytes, url);
    url_dtor(url);
    bytes_dtor(bytes);
    single_shot(5000, app, "1quit()");
    int result = app_exec();
    engine_dtor(engine);
    app_dtor(app);
    free(engine);
    free(app);
    return result;
}
