#include "appearance.h"
#include <QApplication>
#include <QEvent>
#include <QPalette>
#include <QStyleHints>
#include <QWidget>
namespace nh::ui {
Appearance appearanceFromName(const QString& name) {
    return name == "light" ? Appearance::Light : name == "dark" ? Appearance::Dark : Appearance::Auto;
}
QString appearanceName(Appearance appearance) {
    return appearance == Appearance::Light ? "light" : appearance == Appearance::Dark ? "dark" : "auto";
}
AppearanceColors appearanceColors(bool dark) {
    // Warm charcoal and sage; all text pairs, including disabled text,
    // exceed 4.5:1.
    if (dark)
        return {"#242522", "#2e302b", "#f1eee5", "#bdc3b5", "#efb1a1", "#3b4137", "#485140",
                "#aec9a1", "#1e2c20", "#343730", "#b7bdae", "#6a7562", "#c4deaf", "#41463b"};
    return {"#f6f5ef", "#fffef9", "#253d38", "#5c6b63", "#a14432", "#e7ebe2", "#d7e3d4",
            "#315f50", "#fffef7", "#eceee7", "#59665e", "#a2b19f", "#4c7661", "#e5e9df"};
}
namespace {
bool systemDark() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    const auto scheme = qApp->styleHints()->colorScheme();
    if (scheme != Qt::ColorScheme::Unknown)
        return scheme == Qt::ColorScheme::Dark;
#endif
    return qApp->palette().color(QPalette::Window).lightnessF() < .5;
}
class AppearanceController final : public QObject {
  public:
    explicit AppearanceController(QWidget* owner) : QObject(owner), owner_(owner) {
        setObjectName("nixharborAppearanceController");
        qApp->installEventFilter(this);
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
        connect(qApp->styleHints(), &QStyleHints::colorSchemeChanged, this, [this](Qt::ColorScheme scheme) {
            if (preference_ == Appearance::Auto)
                apply(scheme == Qt::ColorScheme::Unknown ? systemDark() : scheme == Qt::ColorScheme::Dark);
        });
#endif
    }
    void select(Appearance preference) {
        preference_ = preference;
        owner_->setProperty("appearancePreference", appearanceName(preference));
        apply(preference == Appearance::Auto ? systemDark() : preference == Appearance::Dark);
    }

  private:
    bool eventFilter(QObject* object, QEvent* event) override {
        if (object == qApp && event->type() == QEvent::ApplicationPaletteChange &&
            preference_ == Appearance::Auto)
            apply(systemDark());
        return false;
    }
    void apply(bool dark) {
        const auto c = appearanceColors(dark);
        owner_->setProperty("resolvedAppearance", dark ? "dark" : "light");
        QPalette palette = owner_->palette();
        for (auto group : {QPalette::Active, QPalette::Inactive, QPalette::Disabled}) {
            const bool disabled = group == QPalette::Disabled;
            for (auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
                palette.setColor(group, role, disabled ? c.disabledText : c.text);
            palette.setColor(group, QPalette::Window, c.background);
            palette.setColor(group, QPalette::Base, c.surface);
            palette.setColor(group, QPalette::AlternateBase, c.button);
            palette.setColor(group, QPalette::Button, disabled ? c.disabled : c.button);
            palette.setColor(group, QPalette::Highlight, c.accent);
            palette.setColor(group, QPalette::HighlightedText, c.accentText);
            palette.setColor(group, QPalette::PlaceholderText, c.muted);
            palette.setColor(group, QPalette::ToolTipBase, c.surface);
            palette.setColor(group, QPalette::ToolTipText, c.text);
            palette.setColor(group, QPalette::Link, c.focus);
        }
        owner_->setPalette(palette);
        QString sheet = R"(
QWidget { color: @text; background: @background; }
QLabel { background: transparent; }
QLabel[role="title"], QLabel[role="heading"] { font-weight: 600; }
QLabel[role="muted"] { color: @muted; }
QLabel[role="error"] { color: @error; }
QFrame[role="card"] { background: @surface; border: 1px solid @border; border-radius: 14px; }
QPushButton { background: @button; border: 1px solid transparent; border-radius: 8px; padding: 9px 16px; font-weight: 600; }
QPushButton:hover { background: @hover; }
QPushButton[primary="true"], QPushButton:checked { background: @accent; color: @accentText; }
QPushButton[primary="true"]:hover, QPushButton:checked:hover { background: @accent; }
QPushButton:disabled { color: @disabledText; background: @disabled; }
QLineEdit, QComboBox, QTextEdit { background: @surface; border: 1px solid @border; border-radius: 8px; padding: 10px; selection-background-color: @accent; selection-color: @accentText; }
QPushButton:focus, QComboBox:focus, QLineEdit:focus, QTextEdit:focus { border: 2px solid @focus; }
QComboBox QAbstractItemView { color: @text; background: @surface; selection-background-color: @accent; selection-color: @accentText; }
QScrollArea { border: none; }
QProgressBar { border: none; background: @track; border-radius: 4px; min-height: 8px; text-align: center; }
QProgressBar::chunk { background: @accent; border-radius: 4px; }
QToolTip { color: @text; background: @surface; border: 1px solid @border; padding: 6px; }
QScrollBar:vertical { background: @background; width: 10px; }
QScrollBar::handle:vertical { background: @border; border-radius: 5px; min-height: 26px; }
QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }
)";
        const std::pair<const char*, QColor> tokens[] = {{"disabledText", c.disabledText},
                                                         {"accentText", c.accentText},
                                                         {"background", c.background},
                                                         {"surface", c.surface},
                                                         {"text", c.text},
                                                         {"muted", c.muted},
                                                         {"error", c.error},
                                                         {"button", c.button},
                                                         {"hover", c.hover},
                                                         {"accent", c.accent},
                                                         {"disabled", c.disabled},
                                                         {"border", c.border},
                                                         {"focus", c.focus},
                                                         {"track", c.track}};
        for (const auto& [name, color] : tokens)
            sheet.replace("@" + QString::fromLatin1(name), color.name());
        owner_->setStyleSheet(sheet);
    }
    QWidget* owner_;
    Appearance preference_{Appearance::Auto};
};
} // namespace
void setAppearance(QWidget* widget, Appearance appearance) {
    AppearanceController* controller = nullptr;
    for (auto* child : widget->children())
        if (child->objectName() == "nixharborAppearanceController")
            controller = static_cast<AppearanceController*>(child);
    if (!controller)
        controller = new AppearanceController(widget);
    controller->select(appearance);
}
} // namespace nh::ui
