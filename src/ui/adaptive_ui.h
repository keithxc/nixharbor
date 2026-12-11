#pragma once
#include "appearance.h"
#include <QWidget>
#include <QIcon>
#include <QLayout>
class QLabel;
class QBoxLayout;
class QMessageBox;
namespace nh::ui {
// All breakpoints use the active font, so text enlargement also changes layout.
int em(const QWidget*, double units);
QLabel* text(const QString&, const QString& role = {}, QWidget* parent = nullptr);
QIcon appIcon(const QString& id, int size = 80);
// Natural-width controls wrap as a row; spare space never enlarges the pills.
class FlowLayout : public QLayout {
  public:
    explicit FlowLayout(QWidget* parent = nullptr);
    ~FlowLayout() override;
    void addItem(QLayoutItem*) override;
    int count() const override;
    QLayoutItem* itemAt(int) const override;
    QLayoutItem* takeAt(int) override;
    bool hasHeightForWidth() const override {
        return true;
    }
    int heightForWidth(int) const override;
    QSize sizeHint() const override;
    QSize minimumSize() const override;
    void setGeometry(const QRect&) override;
    Qt::Orientations expandingDirections() const override {
        return {};
    }

  private:
    int arrange(const QRect&, bool apply) const;
    QList<QLayoutItem*> items_;
};
class AdaptivePanel : public QWidget {
  public:
    explicit AdaptivePanel(QWidget* parent = nullptr);
    void add(QWidget*);
    void clear();

  protected:
    void resizeEvent(QResizeEvent*) override;
    bool event(QEvent*) override;

  private:
    void arrange();
    QList<QWidget*> items_;
    int columns_{};
};
void applyTheme(QWidget*, Appearance = Appearance::Auto);
void localizeMessageBox(QMessageBox*, bool zh);
} // namespace nh::ui
