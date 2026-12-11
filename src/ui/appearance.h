#pragma once
#include <QColor>
#include <QString>
class QWidget;
namespace nh::ui {
enum class Appearance { Auto, Light, Dark };
Appearance appearanceFromName(const QString&);
QString appearanceName(Appearance);
// Semantic tokens are shared by the stylesheet, native palette and contrast
// audit.
struct AppearanceColors {
    QColor background, surface, text, muted, error;
    QColor button, hover, accent, accentText, disabled, disabledText, border, focus, track;
};
AppearanceColors appearanceColors(bool dark);
void setAppearance(QWidget*, Appearance);
} // namespace nh::ui
