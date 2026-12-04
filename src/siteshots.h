#pragma once
#include <QString>

// Website-Bilder aller Fenster (unsichtbar), siehe siteshots.cpp
int siteShots(const QString& outDir);
// Prüft den Stil wie das System und den Weg zurück zum alten Design (unsichtbar), schreibt looktest.txt
int lookTest(const QString& outDir);
