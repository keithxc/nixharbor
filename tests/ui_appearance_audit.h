#pragma once
#include "ui/appearance.h"
#include <QApplication>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStyleHints>
#include <cmath>
#include <stdexcept>
namespace {
double luminance(const QColor& color) {
    auto channel = [](double value) {
        return value <= .04045 ? value / 12.92 : std::pow((value + .055) / 1.055, 2.4);
    };
    return .2126 * channel(color.redF()) + .7152 * channel(color.greenF()) + .0722 * channel(color.blueF());
}
void contrast(const QColor& foreground, const QColor& background, const QString& description) {
    const auto a = luminance(foreground), b = luminance(background);
    const auto ratio = (std::max(a, b) + .05) / (std::min(a, b) + .05);
    if (ratio < 4.5)
        throw std::runtime_error(
            (description + ": contrast " + QString::number(ratio, 'f', 2) + " < 4.5").toStdString());
}
void auditAppearance(QWidget& window) {
    auto* owner = &window;
    while (!owner->property("resolvedAppearance").isValid() && owner->parentWidget())
        owner = owner->parentWidget();
    const auto c = nh::ui::appearanceColors(owner->property("resolvedAppearance").toString() == "dark");
    for (auto background : {c.background, c.surface, c.button, c.hover})
        contrast(c.text, background, "Body text");
    for (auto background : {c.background, c.surface}) {
        contrast(c.muted, background, "Secondary text");
        contrast(c.error, background, "Error text");
        contrast(c.focus, background, "Link text");
    }
    contrast(c.accentText, c.accent, "Selected and primary text");
    contrast(c.disabledText, c.disabled, "Disabled text");
    for (auto* label : window.findChildren<QLabel*>())
        if (label->isVisibleTo(&window) && !label->text().isEmpty()) {
            auto background = c.background;
            for (auto* parent = label->parentWidget(); parent; parent = parent->parentWidget())
                if (parent->property("role").toString() == "card")
                    background = c.surface;
            contrast(label->palette().color(QPalette::WindowText), background, "Label " + label->text());
        }
    for (auto* button : window.findChildren<QPushButton*>())
        if (button->isVisibleTo(&window)) {
            const auto palette = button->palette();
            contrast(palette.color(QPalette::ButtonText), palette.color(QPalette::Button),
                     "Button " + button->text());
        }
    for (auto* input : window.findChildren<QWidget*>())
        if (input->isVisibleTo(&window) &&
            (qobject_cast<QLineEdit*>(input) || qobject_cast<QComboBox*>(input))) {
            contrast(input->palette().color(QPalette::Text), input->palette().color(QPalette::Base),
                     "Input " + input->objectName());
            contrast(input->palette().color(QPalette::PlaceholderText),
                     input->palette().color(QPalette::Base), "Placeholder " + input->objectName());
        }
}
void auditSystemAppearance() {
    QWidget window;
    nh::ui::setAppearance(&window, nh::ui::Appearance::Auto);
    const auto initial = window.property("resolvedAppearance");
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    auto notify = [](Qt::ColorScheme scheme) {
        if (!QMetaObject::invokeMethod(qApp->styleHints(), "colorSchemeChanged", Qt::DirectConnection,
                                       Q_ARG(Qt::ColorScheme, scheme)))
            throw std::runtime_error("Could not exercise Qt system appearance signal");
    };
    for (auto scheme : {Qt::ColorScheme::Dark, Qt::ColorScheme::Light}) {
        notify(scheme);
        if (window.property("resolvedAppearance").toString() !=
            (scheme == Qt::ColorScheme::Dark ? "dark" : "light"))
            throw std::runtime_error("Automatic appearance ignored system change");
    }
    nh::ui::setAppearance(&window, nh::ui::Appearance::Dark);
    notify(Qt::ColorScheme::Light);
    if (window.property("resolvedAppearance").toString() != "dark")
        throw std::runtime_error("Explicit appearance followed system change");
    nh::ui::setAppearance(&window, nh::ui::Appearance::Auto);
    if (window.property("resolvedAppearance") != initial)
        throw std::runtime_error("Returning to Automatic did not restore system appearance");
#else
    // Qt 6.2-6.4 report system changes through the application palette.
    const auto palette = qApp->palette();
    for (auto color : {QColor("#202020"), QColor("#fafafa")}) {
        auto changed = palette;
        changed.setColor(QPalette::Window, color);
        qApp->setPalette(changed);
        QApplication::processEvents();
        if (window.property("resolvedAppearance").toString() != (color.lightnessF() < .5 ? "dark" : "light"))
            throw std::runtime_error("Automatic appearance ignored application palette change");
    }
    qApp->setPalette(palette);
#endif
    for (bool dark : {false, true}) {
        nh::ui::setAppearance(&window, dark ? nh::ui::Appearance::Dark : nh::ui::Appearance::Light);
        auditAppearance(window);
    }
}
} // namespace
