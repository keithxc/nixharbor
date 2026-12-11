#include "store_window.h"
#include <QApplication>
#include <QMessageBox>
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QApplication::setOrganizationName("NixHarbor");
    QApplication::setApplicationName("NixHarbor");
    QApplication::setApplicationVersion(NIXHARBOR_VERSION);
    try {
        nh::ui::StoreWindow window;
        window.show();
        return app.exec();
    } catch (const std::exception& e) {
        QMessageBox::critical(nullptr, "NixHarbor",
                              QObject::tr("Could not open the store.\n%1").arg(QString::fromUtf8(e.what())));
        return 1;
    }
}
