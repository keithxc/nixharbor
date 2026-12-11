#include "adaptive_ui.h"
#include <QApplication>
#include <QFontMetricsF>
#include <QGridLayout>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QResizeEvent>
#include <QPushButton>
#include <QMessageBox>
#include <QTextEdit>
#include <QTimer>
#include <cmath>
#include <algorithm>
namespace nh::ui {
int em(const QWidget* w, double units) {
    return std::ceil(QFontMetricsF(w->font()).height() * units);
}
QLabel* text(const QString& value, const QString& role, QWidget* parent) {
    auto* l = new QLabel(value, parent);
    l->setTextFormat(Qt::PlainText);
    l->setWordWrap(true);
    l->setProperty("role", role);
    if (role == "title" || role == "heading") {
        auto f = QApplication::font();
        if (f.pointSizeF() > 0)
            f.setPointSizeF(f.pointSizeF() * (role == "title" ? 1.8 : 1.2));
        else
            f.setPixelSize(qRound(f.pixelSize() * (role == "title" ? 1.8 : 1.2)));
        f.setWeight(QFont::DemiBold);
        l->setFont(f);
    }
    l->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    return l;
}
QIcon appIcon(const QString& id, int size) {
    QPixmap pix(size, size);
    pix.fill(Qt::transparent);
    QPainter p(&pix);
    p.setRenderHint(QPainter::Antialiasing);
    p.scale(size / 80., size / 80.);
    QColor bg = id == "vlc"        ? QColor("#f4dfc6")
                : id == "wechat"   ? QColor("#dcebdc")
                : id == "qq"       ? QColor("#dce7ee")
                : id == "gimp"     ? QColor("#e9dfd5")
                : id == "inkscape" ? QColor("#e0e1ee")
                                   : QColor("#dce8e5");
    p.setPen(Qt::NoPen);
    p.setBrush(bg);
    p.drawRoundedRect(QRectF(0, 0, 80, 80), 20, 20);
    p.setPen(QPen(QColor("#284e49"), 3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    if (id == "vlc") {
        QPainterPath cone;
        cone.moveTo(24, 59);
        cone.lineTo(39, 20);
        cone.lineTo(55, 59);
        cone.closeSubpath();
        p.fillPath(cone, QColor("#c2783c"));
        p.setPen(QPen(QColor("#fff9ee"), 4));
        p.drawLine(33, 36, 46, 36);
        p.drawLine(28, 49, 51, 49);
        p.drawLine(20, 61, 60, 61);
    } else if (id == "qq") {
        p.setPen(Qt::NoPen);
        p.setBrush(QColor("#35526a"));
        p.drawEllipse(QRectF(24, 17, 32, 46));
        p.setBrush(QColor("#fffef7"));
        p.drawEllipse(QRectF(30, 35, 20, 25));
        p.setBrush(QColor("#c2783c"));
        p.drawEllipse(QRectF(33, 29, 14, 6));
        p.setBrush(QColor("#fffef7"));
        p.drawEllipse(QRectF(32, 23, 5, 7));
        p.drawEllipse(QRectF(43, 23, 5, 7));
        p.setBrush(QColor("#35526a"));
        p.drawEllipse(QPointF(35, 26), 1.5, 2);
        p.drawEllipse(QPointF(45, 26), 1.5, 2);
        p.setPen(QPen(QColor("#bf6650"), 5));
        p.drawLine(24, 39, 56, 39);
        p.drawLine(49, 40, 53, 49);
    } else if (id == "wechat") {
        p.setBrush(QColor("#477761"));
        p.setPen(Qt::NoPen);
        p.drawEllipse(QRectF(15, 21, 39, 31));
        QPolygonF tail{QPointF(23, 46), QPointF(21, 57), QPointF(35, 49)};
        p.drawPolygon(tail);
        p.setBrush(QColor("#f9fbef"));
        p.drawEllipse(QRectF(34, 36, 32, 25));
        p.setBrush(QColor("#284e49"));
        p.drawEllipse(QPointF(46, 47), 2, 2);
        p.drawEllipse(QPointF(57, 47), 2, 2);
    } else if (id == "alacritty") {
        p.drawRoundedRect(QRectF(16, 21, 48, 39), 5, 5);
        p.drawLine(25, 32, 34, 40);
        p.drawLine(34, 40, 25, 48);
        p.drawLine(40, 49, 53, 49);
    } else if (id == "gimp") {
        p.drawEllipse(QRectF(17, 23, 44, 35));
        p.drawEllipse(QPointF(29, 35), 3, 4);
        p.drawEllipse(QPointF(48, 35), 3, 4);
        p.drawArc(QRectF(27, 36, 25, 15), 190 * 16, 150 * 16);
        p.setPen(QPen(QColor("#a16845"), 5, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(48, 53, 63, 27);
        p.setBrush(QColor("#284e49"));
        p.setPen(Qt::NoPen);
        p.drawEllipse(QRectF(43, 50, 9, 12));
    } else {
        QPainterPath nib;
        nib.moveTo(20, 58);
        nib.lineTo(31, 29);
        nib.lineTo(56, 19);
        nib.lineTo(51, 47);
        nib.closeSubpath();
        p.drawPath(nib);
        p.drawLine(20, 58, 41, 37);
        p.drawEllipse(QPointF(42, 35), 4, 4);
        p.drawLine(19, 64, 61, 64);
    }
    return QIcon(pix);
}
FlowLayout::FlowLayout(QWidget* parent) : QLayout(parent) {
    setContentsMargins(0, 0, 0, 0);
    setSpacing(8);
}
FlowLayout::~FlowLayout() {
    while (auto* item = takeAt(0))
        delete item;
}
void FlowLayout::addItem(QLayoutItem* item) {
    items_.append(item);
    invalidate();
}
int FlowLayout::count() const {
    return items_.size();
}
QLayoutItem* FlowLayout::itemAt(int i) const {
    return items_.value(i);
}
QLayoutItem* FlowLayout::takeAt(int i) {
    return i >= 0 && i < items_.size() ? items_.takeAt(i) : nullptr;
}
int FlowLayout::heightForWidth(int width) const {
    return arrange(QRect(0, 0, width, 0), false);
}
QSize FlowLayout::sizeHint() const {
    QSize size;
    for (auto* item : items_) {
        size.rwidth() += item->sizeHint().width() + spacing();
        size.setHeight(std::max(size.height(), item->sizeHint().height()));
    }
    if (!items_.isEmpty())
        size.rwidth() -= spacing();
    return size;
}
QSize FlowLayout::minimumSize() const {
    QSize size;
    for (auto* item : items_)
        size = size.expandedTo(item->minimumSize());
    return size;
}
void FlowLayout::setGeometry(const QRect& rect) {
    QLayout::setGeometry(rect);
    arrange(rect, true);
}
int FlowLayout::arrange(const QRect& rect, bool apply) const {
    int x = rect.x(), y = rect.y(), rowHeight = 0;
    for (auto* item : items_) {
        if (item->isEmpty())
            continue;
        auto size = item->sizeHint().expandedTo(item->minimumSize());
        if (x > rect.x() && x + size.width() > rect.x() + rect.width()) {
            x = rect.x();
            y += rowHeight + spacing();
            rowHeight = 0;
        }
        if (apply)
            item->setGeometry(QRect(QPoint(x, y), size));
        x += size.width() + spacing();
        rowHeight = std::max(rowHeight, size.height());
    }
    return y - rect.y() + rowHeight;
}
AdaptivePanel::AdaptivePanel(QWidget* p) : QWidget(p) {
    auto* g = new QGridLayout(this);
    g->setContentsMargins(0, 0, 0, 0);
    g->setSpacing(16);
    g->setSizeConstraint(QLayout::SetMinimumSize);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
}
void AdaptivePanel::add(QWidget* w) {
    items_.append(w);
    w->setParent(this);
    columns_ = 0;
    arrange();
}
void AdaptivePanel::clear() {
    while (auto* i = layout()->takeAt(0)) {
        delete i;
    }
    qDeleteAll(items_);
    items_.clear();
    columns_ = 0;
}
void AdaptivePanel::arrange() {
    int cols = width() >= em(this, 56) ? 2 : 1;
    if (cols == columns_)
        return;
    columns_ = cols;
    auto* g = static_cast<QGridLayout*>(layout());
    while (auto* i = g->takeAt(0))
        delete i;
    for (int i = 0; i < items_.size(); ++i)
        g->addWidget(items_[i], i / cols, i % cols);
    g->setColumnStretch(0, 1);
    g->setColumnStretch(1, cols == 2 ? 1 : 0);
}
void AdaptivePanel::resizeEvent(QResizeEvent* e) {
    QWidget::resizeEvent(e);
    arrange();
}
bool AdaptivePanel::event(QEvent* e) {
    if (e->type() == QEvent::FontChange) {
        columns_ = 0;
        arrange();
    }
    return QWidget::event(e);
}
namespace {
// Styled native buttons can otherwise report a smaller minimum height than their
// font. Apply this to generated dialog buttons as well as our own controls.
class ControlSizing : public QObject {
  public:
    explicit ControlSizing(QWidget* owner) : QObject(owner), owner_(owner) {}
    bool eventFilter(QObject* object, QEvent* event) override {
        if (event->type() == QEvent::Show || event->type() == QEvent::FontChange ||
            event->type() == QEvent::PolishRequest) {
            auto* b = qobject_cast<QPushButton*>(object);
            if (b && owner_->isAncestorOf(b)) {
                const QFontMetricsF metrics(b->font());
                b->setMinimumSize(std::ceil(metrics.horizontalAdvance(b->text()) + 34),
                                  std::ceil(metrics.height() + 20));
                b->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
            }
        }
        return false;
    }

  private:
    QWidget* owner_;
};
} // namespace
void applyTheme(QWidget* w) {
    qApp->installEventFilter(new ControlSizing(w));
    w->setStyleSheet(R"(
QWidget { color: #253d38; background: #f6f5ef; }
QLabel { background: transparent; }
QLabel[role="title"], QLabel[role="heading"] { font-weight: 600; }
QLabel[role="muted"] { color: #65736c; }
QLabel[role="error"] { color: #a14432; }
QFrame[role="card"] { background: #fffef9; border: 1px solid #dce1d6; border-radius: 14px; }
QPushButton { background: #e7ebe2; border: 1px solid transparent; border-radius: 8px; padding: 9px 16px; font-weight: 600; }
QPushButton:hover { background: #d7e3d4; }
QPushButton:focus, QComboBox:focus, QLineEdit:focus { border: 2px solid #6d9180; }
QPushButton[primary="true"] { background: #315f50; color: #fffef7; }
QPushButton:checked { background: #315f50; color: #fffef7; }
QPushButton:disabled { color: #89938b; background: #eceee7; }
QLineEdit, QComboBox { background: #fffef9; border: 1px solid #cbd5c9; border-radius: 8px; padding: 10px; }
QComboBox QAbstractItemView { background: #fffef9; selection-background-color: #d7e3d4; }
QScrollArea { border: none; }
QProgressBar { border: none; background: #e5e9df; border-radius: 4px; min-height: 8px; text-align: center; }
QProgressBar::chunk { background: #608770; border-radius: 4px; }
)");
}
void localizeMessageBox(QMessageBox* box, bool zh) {
    for (auto type : {QMessageBox::Ok, QMessageBox::Cancel, QMessageBox::Yes, QMessageBox::No}) {
        if (auto* b = box->button(type)) {
            if (zh)
                b->setText(type == QMessageBox::Ok       ? "确定"
                           : type == QMessageBox::Cancel ? "取消"
                           : type == QMessageBox::Yes    ? "删除"
                                                         : "保留");
        }
    }
    // Qt initializes the private details toggle's text during showEvent, and
    // excludes it from QMessageBox::buttons(). Localize after that initialization.
    QTimer::singleShot(0, box, [box, zh] {
        for (auto* b : box->findChildren<QPushButton*>())
            if (!box->detailedText().isEmpty() && box->standardButton(b) == QMessageBox::NoButton) {
                auto update = [box, b, zh] {
                    auto* details = box->findChild<QTextEdit*>();
                    const bool shown = details && details->isVisible();
                    b->setText(zh ? (shown ? "隐藏详情…" : "显示详情…")
                                  : (shown ? "Hide details…" : "Show details…"));
                };
                update();
                QObject::connect(b, &QAbstractButton::clicked, box,
                                 [box, update] { QTimer::singleShot(0, box, update); });
            }
    });
}
} // namespace nh::ui
