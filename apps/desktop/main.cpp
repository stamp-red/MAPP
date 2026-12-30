#include "workspace.hpp"
#include <QApplication>

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    desktop::applyTheme();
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
