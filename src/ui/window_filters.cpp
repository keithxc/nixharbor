#include "store_window.h"
#include "adaptive_ui.h"
#include "../core/catalog_query.h"
#include <QApplication>
#include <QKeyEvent>
#include <QLineEdit>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>
namespace nh::ui {
void StoreWindow::filterControls(const Catalog& available) {
    auto categories = catalogCategories(available);
    const auto selected = filters().category.toStdString();
    // Keep an active category available even if a refresh removes its last app.
    if (!selected.empty() && std::find(categories.begin(), categories.end(), selected) == categories.end())
        categories.push_back(selected);
    auto* container = new QWidget;
    container->setObjectName("categories");
    container->setAccessibleName(tr("App categories", "应用分类"));
    auto* flow = new FlowLayout(container);
    categories.insert(categories.begin(), "");
    for (const auto& id : categories) {
        auto* chip = new QPushButton(id.empty() ? tr("All apps", "全部")
                                                : QString::fromStdString(categoryLabel(id, zh_)));
        chip->setObjectName("category_" + QString::fromStdString(id));
        chip->setCheckable(true);
        chip->setChecked(filters().category.toStdString() == id);
        chip->setAccessibleName(chip->text());
        chip->installEventFilter(this);
        flow->addWidget(chip);
        connect(chip, &QPushButton::clicked, this, [this, id] {
            filters().category = QString::fromStdString(id);
            render();
            restoreFocus("category_" + QString::fromStdString(id));
        });
    }
    body_->addWidget(container);
}
void StoreWindow::resetFilters() {
    filters() = {};
    search_->clear();
    render();
    search_->setFocus(Qt::ShortcutFocusReason);
    restoreFocus("search");
}
void StoreWindow::restoreFocus(const QString& name) {
    if (name.isEmpty())
        return;
    // Newly added page children become visible when Qt services the layout
    // request; focusing them synchronously during render silently fails.
    QTimer::singleShot(0, this, [this, name] {
        for (auto* widget : root_->findChildren<QWidget*>(name))
            if (widget->isVisibleTo(root_) && widget->isEnabled()) {
                widget->setFocus(Qt::OtherFocusReason);
                return;
            }
    });
}
bool StoreWindow::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() != QEvent::KeyPress)
        return QMainWindow::eventFilter(watched, event);
    const auto key = static_cast<QKeyEvent*>(event)->key();
    if (watched == search_) {
        if (key == Qt::Key_Escape) {
            resetFilters();
            return true;
        }
        if (key == Qt::Key_Down) {
            restoreFocus("category_" + filters().category);
            return true;
        }
    }
    if (watched->objectName().startsWith("category_") &&
        (key == Qt::Key_Left || key == Qt::Key_Right || key == Qt::Key_Home || key == Qt::Key_End)) {
        auto* current = qobject_cast<QPushButton*>(watched);
        auto chips = current->parentWidget()->findChildren<QPushButton*>();
        const int n = chips.size();
        if (!n)
            return false;
        int index = chips.indexOf(current);
        index = key == Qt::Key_Home ? 0 : key == Qt::Key_End ? n - 1
                : (index + (key == Qt::Key_Left ? n - 1 : 1)) % n;
        chips[index]->setFocus(Qt::TabFocusReason);
        chips[index]->click();
        return true;
    }
    return QMainWindow::eventFilter(watched, event);
}
} // namespace nh::ui
