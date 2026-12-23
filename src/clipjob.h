#pragma once
#include <QByteArray>
#include <QList>
#include <QSize>
#include <QString>
#include <QStringList>
#include <functional>

// Einen Pufferausschnitt als MP4 speichern. Läuft in einem eigenen Thread und bekommt die Daten direkt aus dem
// Arbeitsspeicher (früher erst als .ts auf die Platte, von dort wieder gelesen - bei langen Clips über 1 GB doppelt).
struct ClipJob {
    QList<QByteArray> data;  // MPEG-TS ab einem Keyframe, Bild und Ton beginnen gleichzeitig
    QString out;
    int secs = 0;
    bool wantAudio = false;
    bool joined = false;     // aus mehreren Aufnahme-Abschnitten: Lücken im Ton mit Stille füllen
    double skip = 0;         // beim Umrechnen: so viele Sekunden nach dem Keyframe geht es los
    QStringList before;      // Umrechnen: globale Optionen, leer = nur umpacken
    QStringList video;       // Umrechnen: Filter + Encoder
    bool canCopy = true;     // Umpacken ginge auch (als Rückfall, wenn das Umrechnen scheitert)

    struct Result {
        bool ok = false;
        QString note;  // Fehler, oder was dem Clip fehlt (leer = vollständig)
    };
    Result run() const;
};

// ffmpeg ausführen und warten (background = nur mit der Rechenzeit, die Spiele übrig lassen); feed geht an stdin. progress bekommt Zeilen von stdout, false = abbrechen
bool runQuietly(const QStringList& args, const QList<QByteArray>& feed, int timeoutMs, QByteArray* out, QString* err,
                const std::function<bool(const QByteArray&)>& progress = {}, bool background = true);
// Optionen weglassen, die dieses ffmpeg ablehnt (recorder.cpp)
QStringList withoutRejected(const QStringList& args);
