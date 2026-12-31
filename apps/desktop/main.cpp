#include "workspace.hpp"
#include <QApplication>

#ifdef MAPP_DESKTOP_SMOKE
int runInstalledSmoke();
#endif

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    desktop::applyTheme();
    if (app.arguments().mid(1) == QStringList{"--smoke"}) {
#ifdef MAPP_DESKTOP_SMOKE
        return runInstalledSmoke();
#else
        qWarning("Rebuild with MAPP_DESKTOP_SMOKE enabled to run the installed check.");
        return 2;
#endif
    }
    desktop::Workspace window;
    window.show();
    auto args = app.arguments();
    if (args.size() == 3) {
        if (args[1] == "--large")
            window.openLarge(args[2]);
        else
            window.openPair(args[1], args[2]);
    }
    return app.exec();
}
