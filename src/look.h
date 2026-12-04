#pragma once
#include <QColor>
#include <QIcon>
#include <QPixmap>
#include <QString>

// Farben + Stylesheet (Akzentfarbe und Hell/Dunkel sind einstellbar)
struct Palette {
    QColor bg, panel, panel2, border, text, muted, accent, accentText, hover;
};
Palette makePalette(const QString& accent, bool dark);
QString styleSheet(const Palette& p);
// Stil: Standard (bisheriges Aussehen) oder Minimal - gilt für makePalette() und styleSheet()
void setMinimalLook(bool on);
bool minimalLook();
// Stil Acryl: rauchiger Hintergrund in der Akzentfarbe, Flächen wie mattes Glas (hat Vorrang vor Minimal)
void setAcrylLook(bool on);
bool acrylLook();
const QList<QColor>& accentChoices();
// Stil wie das System (1.10): Windows 11 (Fluent) bzw. GNOME (libadwaita). Classic = das bisherige Aussehen (Standard,
// Minimal oder Acryl). "auto" ergibt Fluent unter Windows, Adwaita unter Linux, sonst Classic.
enum class Skin { Classic, Fluent, Adwaita };
Skin skinFor(const QString& look);
void setSkin(Skin s);
Skin skin();
// Qt-Stil und Palette zum Stil: windows11 (Qt >= 6.7, sonst windowsvista) bzw. Fusion mit Adwaita-Farben;
// Classic stellt den ursprünglichen Qt-Stil und die ursprüngliche Palette wieder her.
void applyAppStyle(const Palette& p);
QString originalStyleName();
// Name des gerade gesetzten Qt-Stils (style()->name() ist leer, solange ein Stylesheet aktiv ist)
QString currentStyleName();

// Logos + Symbole (mit QPainter gezeichnet)
QPixmap cliplineLogo(int size, bool recording = false, bool paused = false);
QIcon cliplineIcon();

enum class Ic { Record, Folder, Gear, Play, Edit, Reveal, Trash, Rename, Pause, Check };
QIcon icon(Ic id, const QColor& c);

// Mausrad scrollt weich (kurze Animation statt Sprüngen), wie im Browser. Touchpads scrollen schon weich.
class QAbstractScrollArea;
void enableSmoothScroll(QAbstractScrollArea* area);
// Mausrad verstellt keine Auswahllisten/Regler/Zahlenfelder mehr, sondern scrollt die Seite
void installNoWheelChange();
