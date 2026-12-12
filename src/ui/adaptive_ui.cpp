#include "adaptive_ui.h"
#include <QApplication>
#include <QFontMetricsF>
#include <QGridLayout>
#include <QIconEngine>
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
namespace {
// Keep the artwork in an 80-unit square; the engine renders it at the requested
// pixel resolution instead of enlarging a previously rasterized icon.
void drawAppIcon(QPainter& p, const QString& id) {
    p.setRenderHint(QPainter::Antialiasing);
    QColor bg = id == "vlc"        ? QColor("#f4dfc6")
                : id == "wechat"   ? QColor("#dcebdc")
                : id == "qq"       ? QColor("#dce7ee")
                : id == "gimp"     ? QColor("#e9dfd5")
                : id == "inkscape" ? QColor("#e0e1ee")
                : id == "firefox"  ? QColor("#ede3d8")
                : id == "libreoffice" ? QColor("#e4e9dd")
                : id == "vscodium" ? QColor("#dfe8e5")
                : id == "obs-studio" ? QColor("#e6e5df")
                : id == "audacity" ? QColor("#e5e7df")
                : id == "thunderbird" ? QColor("#e0e8e7")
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
    } else if (id == "firefox") {
        p.setPen(Qt::NoPen);
        p.setBrush(QColor("#527a75"));
        p.drawEllipse(QRectF(22, 23, 39, 39));
        p.setPen(QPen(QColor("#a8bcb2"), 2));
        p.drawArc(QRectF(30, 25, 22, 34), 75 * 16, 225 * 16);
        p.drawArc(QRectF(24, 32, 35, 18), 185 * 16, 170 * 16);
        QPainterPath fox;
        fox.moveTo(20, 20);
        fox.lineTo(31, 28);
        fox.lineTo(39, 17);
        fox.lineTo(40, 29);
        fox.lineTo(52, 33);
        fox.lineTo(43, 40);
        fox.lineTo(34, 37);
        fox.cubicTo(28, 43, 33, 54, 44, 55);
        fox.cubicTo(57, 56, 65, 46, 62, 31);
        fox.cubicTo(75, 48, 60, 68, 41, 67);
        fox.cubicTo(19, 67, 11, 51, 17, 36);
        fox.lineTo(20, 20);
        p.fillPath(fox, QColor("#b58159"));
        QPainterPath tail;
        tail.moveTo(18, 40);
        tail.cubicTo(17, 57, 34, 65, 47, 61);
        tail.cubicTo(33, 61, 25, 54, 27, 46);
        tail.closeSubpath();
        p.fillPath(tail, QColor("#d4b28b"));
    } else if (id == "libreoffice") {
        QPainterPath page;
        page.moveTo(24, 16);
        page.lineTo(45, 16);
        page.lineTo(59, 30);
        page.lineTo(59, 64);
        page.lineTo(24, 64);
        page.closeSubpath();
        p.setPen(QPen(QColor("#53735c"), 3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(QColor("#faf8ee"));
        p.drawPath(page);
        p.setBrush(QColor("#a9bba0"));
        p.drawPolygon(QPolygonF{QPointF(45, 16), QPointF(45, 30), QPointF(59, 30)});
        p.drawLine(32, 40, 50, 40);
        p.drawLine(32, 47, 50, 47);
        p.drawLine(32, 54, 44, 54);
    } else if (id == "vscodium") {
        // The crossed ribbon and its open right-hand loop stay legible at 24 px.
        const QPolygonF ribbon{QPointF(57, 16), QPointF(67, 21), QPointF(67, 59),
                               QPointF(57, 64), QPointF(32, 46), QPointF(21, 55),
                               QPointF(14, 49), QPointF(25, 40), QPointF(14, 31),
                               QPointF(21, 25), QPointF(32, 34)};
        p.setPen(Qt::NoPen);
        p.setBrush(QColor("#527f77"));
        p.drawPolygon(ribbon);
        p.setBrush(bg);
        p.drawPolygon(QPolygonF{QPointF(56, 29), QPointF(41, 40), QPointF(56, 51)});
        p.setPen(QPen(QColor("#a6bcb1"), 2.5, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(60, 25, 60, 55);
    } else if (id == "obs-studio") {
        p.setPen(Qt::NoPen);
        p.setBrush(QColor("#405650"));
        p.drawEllipse(QRectF(13, 13, 54, 54));
        p.save();
        p.translate(40, 40);
        for (int blade = 0; blade < 3; ++blade) {
            QPainterPath swirl;
            swirl.moveTo(-2, 1);
            swirl.cubicTo(-17, 5, -25, -9, -16, -19);
            swirl.cubicTo(-20, -6, -8, -2, -2, -7);
            swirl.cubicTo(6, -15, 16, -8, 15, -1);
            swirl.cubicTo(10, -7, 3, -6, -2, 1);
            p.fillPath(swirl, QColor("#e4e7dc"));
            p.rotate(120);
        }
        p.restore();
    } else if (id == "audacity") {
        p.setPen(QPen(QColor("#4f706c"), 7, Qt::SolidLine, Qt::RoundCap));
        p.drawArc(QRectF(18, 17, 44, 49), 0, 180 * 16);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor("#4f706c"));
        p.drawRoundedRect(QRectF(15, 37, 11, 25), 4, 4);
        p.drawRoundedRect(QRectF(54, 37, 11, 25), 4, 4);
        p.setPen(QPen(QColor("#b08a5b"), 3, Qt::SolidLine, Qt::RoundCap));
        const int heights[] = {8, 18, 30, 16, 24, 10};
        for (int i = 0; i < 6; ++i)
            p.drawLine(QPointF(30 + i * 4, 46 - heights[i] / 2.),
                       QPointF(30 + i * 4, 46 + heights[i] / 2.));
    } else if (id == "thunderbird") {
        QPainterPath bird;
        bird.moveTo(60, 27);
        bird.cubicTo(55, 14, 38, 11, 26, 20);
        bird.cubicTo(11, 29, 10, 50, 25, 62);
        bird.lineTo(20, 65);
        bird.cubicTo(43, 74, 67, 60, 66, 39);
        bird.lineTo(60, 27);
        p.fillPath(bird, QColor("#587c80"));
        p.setPen(QPen(QColor("#385e63"), 2.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(QColor("#f6f5e9"));
        p.drawRoundedRect(QRectF(26, 34, 35, 24), 3, 3);
        p.drawPolyline(QPolygonF{QPointF(28, 37), QPointF(43, 48), QPointF(59, 37)});
        QPainterPath wing;
        wing.moveTo(22, 27);
        wing.cubicTo(17, 40, 20, 53, 36, 59);
        wing.lineTo(29, 50);
        wing.lineTo(35, 49);
        wing.cubicTo(23, 43, 24, 36, 28, 30);
        wing.closeSubpath();
        p.fillPath(wing, QColor("#a3b8b4"));
        p.setPen(Qt::NoPen);
        p.setBrush(QColor("#c3aa7d"));
        p.drawPolygon(QPolygonF{QPointF(57, 25), QPointF(68, 30), QPointF(57, 33)});
        p.setBrush(QColor("#f6f5e9"));
        p.drawEllipse(QPointF(52, 26), 2, 2);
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
}
class AppIconEngine final : public QIconEngine {
  public:
    AppIconEngine(const QString& id, int size)
        : id_(id), size_(size > 0 ? std::clamp(size, 1, 4096) : 80) {}
    QIconEngine* clone() const override { return new AppIconEngine(*this); }
    QString key() const override { return QStringLiteral("NixHarborAppIcon"); }
    bool isNull() override { return false; }
    QSize actualSize(const QSize& size, QIcon::Mode, QIcon::State) override {
        const int side = boundedSide(size);
        return QSize(side, side);
    }
    void paint(QPainter* painter, const QRect& rect, QIcon::Mode, QIcon::State) override {
        if (!painter || rect.isEmpty())
            return;
        painter->save();
        const qreal side = std::min(rect.width(), rect.height());
        painter->translate(rect.x() + (rect.width() - side) / 2,
                           rect.y() + (rect.height() - side) / 2);
        painter->scale(side / 80., side / 80.);
        drawAppIcon(*painter, id_);
        painter->restore();
    }
    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override {
        return render(boundedSide(size), 1., mode, state);
    }
    QPixmap scaledPixmap(const QSize& size, QIcon::Mode mode, QIcon::State state,
                         qreal scale) override {
        if (!std::isfinite(scale) || scale <= 0)
            scale = 1.;
        // Before Qt 6.8 QIcon passes a physical pixel size here; newer Qt
        // passes a logical size. In both cases render once at physical size.
#if QT_VERSION < QT_VERSION_CHECK(6, 8, 0)
        const int pixels = boundedSide(size);
#else
        const int pixels = int(std::clamp(std::ceil(boundedSide(size) * scale), 1., 4096.));
#endif
        return render(pixels, scale, mode, state);
    }

  private:
    int boundedSide(const QSize& size) const {
        return size.isEmpty() ? size_ : std::clamp(std::min(size.width(), size.height()), 1, 4096);
    }
    QPixmap render(int pixels, qreal scale, QIcon::Mode mode, QIcon::State state) {
        QPixmap pix(pixels, pixels);
        pix.fill(Qt::transparent);
        {
            QPainter painter(&pix);
            paint(&painter, QRect(0, 0, pixels, pixels), mode, state);
        }
        pix.setDevicePixelRatio(scale);
        return pix;
    }
    QString id_;
    int size_;
};
} // namespace
QIcon appIcon(const QString& id, int size) {
    return QIcon(new AppIconEngine(id, size));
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
void applyTheme(QWidget* w, Appearance appearance) {
    if (!w->property("controlSizingInstalled").toBool()) {
        qApp->installEventFilter(new ControlSizing(w));
        w->setProperty("controlSizingInstalled", true);
    }
    setAppearance(w, appearance);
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
