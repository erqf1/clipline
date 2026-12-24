#include "gallery.h"

#include <cmath>

#include <QCloseEvent>
#include <algorithm>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QSet>
#include <QInputDialog>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QStyledItemDelegate>
#include <QUrl>
#include <QVBoxLayout>
#include "controller.h"
#include "i18n.h"
#include "look.h"
#include "platform.h"
#include "recproc.h"

static constexpr int kPathRole = Qt::UserRole + 1;
static constexpr int kSizeRole = Qt::UserRole + 2;
static constexpr int kTimeRole = Qt::UserRole + 3;

// ---------------------------------------------------------------- ThumbCache
ThumbCache::ThumbCache(QObject* parent) : QObject(parent) {
    dir_ = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/thumbs";
    QDir().mkpath(dir_);
    index_ = std::make_unique<QSettings>(dir_ + "/index.ini", QSettings::IniFormat);
}

// Vorschaubilder nur für das behalten, was gerade gebraucht wird: 1000 Clips wären sonst ~500 MB
void ThumbCache::shrinkCache() {
    if (cache_.size() < 300) return;
    for (auto it = cache_.begin(); it != cache_.end();) it = it->pending ? std::next(it) : cache_.erase(it);
}

QString ThumbCache::key(const QString& path) const {
    QFileInfo fi(path);
    const QByteArray k = (path + "|" + QString::number(fi.size()) + "|" +
                          QString::number(fi.lastModified().toMSecsSinceEpoch())).toUtf8();
    return QCryptographicHash::hash(k, QCryptographicHash::Sha1).toHex().left(20);
}

const ThumbCache::Info& ThumbCache::get(const QString& path) {
    auto it = cache_.find(path);
    if (it != cache_.end()) return *it;
    shrinkCache();
    Info info;
    const QString k = key(path);
    const QString jpg = dir_ + "/" + k + ".jpg";
    if (QFileInfo::exists(jpg) && index_->contains(k)) {
        info.pix.load(jpg);
        info.duration = index_->value(k).toDouble();
    } else {
        info.pending = true;
        queue_ << path;
        QTimer::singleShot(0, this, &ThumbCache::next);
    }
    return *cache_.insert(path, info);
}

void ThumbCache::next() {
    if (proc_ || queue_.isEmpty()) return;
    cur_ = queue_.takeFirst();
    const QString jpg = dir_ + "/" + key(cur_) + ".jpg";
    proc_ = new QProcess(this);
    connect(proc_, &QProcess::finished, this, [this, jpg] {
        const QString err = QString::fromUtf8(proc_->readAllStandardError());
        proc_->deleteLater();
        proc_ = nullptr;
        Info& info = cache_[cur_];
        info.pending = false;
        auto m = QRegularExpression(R"(Duration:\s*(\d+):(\d+):(\d+(?:\.\d+)?))").match(err);
        if (m.hasMatch()) info.duration = m.captured(1).toInt() * 3600 + m.captured(2).toInt() * 60 + m.captured(3).toDouble();
        info.pix.load(jpg);
        index_->setValue(key(cur_), info.duration);
        emit ready(cur_);
        next();
    });
    applyPriority(*proc_, ProcPriority::Background);
    proc_->start(ffmpegPath(), {"-hide_banner", "-y", "-threads", "1", "-ss", "1", "-i", cur_, "-frames:v", "1", "-vf", "scale=480:-2",
                                "-q:v", "4", jpg});
}

// ---------------------------------------------------------------- Kachel-Darstellung
namespace {
class TileDelegate : public QStyledItemDelegate {
public:
    TileDelegate(ThumbCache* t, const Palette& pal, const OpeningHint* opening, QObject* parent)
        : QStyledItemDelegate(parent), thumbs_(t), pal_(pal), opening_(opening) {}
    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override { return QSize(276, 222); }

    void paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& idx) const override {
        const Palette& pal = pal_;
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setRenderHint(QPainter::SmoothPixmapTransform);
        const QRectF card = QRectF(opt.rect).adjusted(8, 8, -8, -8);
        const bool sel = opt.state & QStyle::State_Selected, hov = opt.state & QStyle::State_MouseOver;
        p->setPen(QPen(sel ? pal.accent : hov ? pal.border.lighter(130) : pal.border, sel ? 2 : 1));
        p->setBrush(pal.panel);
        p->drawRoundedRect(card, 10, 10);

        const QString path = idx.data(kPathRole).toString();
        const ThumbCache::Info& info = thumbs_->get(path);
        const QRectF thumb(card.left() + 1, card.top() + 1, card.width() - 2, (card.width() - 2) * 9.0 / 16.0);
        // Vorschaubild fertig skaliert und mit runden Ecken aus dem Zwischenspeicher - beim Scrollen wird so nichts
        // mehr pro Bild neu gerechnet (vorher: jedes Bild in jedem Frame skaliert und weich beschnitten -> Ruckeln)
        const qreal dpr = p->device() ? p->device()->devicePixelRatioF() : 1.0;
        p->drawPixmap(thumb.topLeft(), roundedThumb(path, info.pix, thumb.size(), dpr, pal.panel2));
        const bool opening = opening_->active() && opening_->path == path;
        QPainterPath clip;
        clip.addRoundedRect(thumb, 9, 9);
        if (hov || opening) p->setClipPath(clip);  // nur für die Kachel unter der Maus
        if (hov && !opening) {  // Abspiel-Symbol beim Überfahren
            p->fillRect(thumb, QColor(0, 0, 0, 70));
            p->setPen(Qt::NoPen);
            p->setBrush(QColor(255, 255, 255, 230));
            p->drawEllipse(thumb.center(), 22, 22);
            QPainterPath tri;
            const QPointF c = thumb.center();
            tri.moveTo(c + QPointF(-6, -10)); tri.lineTo(c + QPointF(11, 0)); tri.lineTo(c + QPointF(-6, 10)); tri.closeSubpath();
            p->setBrush(QColor("#15161c"));
            p->drawPath(tri);
        }
        if (opening) {  // gerade angeklickt: kurz grau mit drehendem Ladekreis
            const qint64 ms = opening_->clock.elapsed();
            p->setOpacity(std::clamp((OpeningHint::kMs - ms) / 250.0, 0.0, 1.0));  // am Ende sanft weg
            p->fillRect(thumb, QColor(24, 26, 32, 205));
            const QPointF c = thumb.center() - QPointF(0, 10);
            const QRectF ring(c.x() - 15, c.y() - 15, 30, 30);
            p->setBrush(Qt::NoBrush);
            p->setPen(QPen(QColor(255, 255, 255, 55), 3));
            p->drawEllipse(ring);
            p->setPen(QPen(QColor(232, 234, 240), 3, Qt::SolidLine, Qt::RoundCap));
            p->drawArc(ring, int(-ms * 0.45 * 16) % (360 * 16), 100 * 16);  // ~450°/s im Uhrzeigersinn
            QFont f = opt.font;
            f.setPixelSize(12);
            f.setWeight(QFont::DemiBold);
            p->setFont(f);
            p->setPen(QColor(196, 199, 208));
            p->drawText(QRectF(thumb.left(), c.y() + 22, thumb.width(), 20), Qt::AlignCenter, L("Opening…"));
            p->setOpacity(1.0);
        }
        p->setClipping(false);
        if (info.duration > 0) {
            const int d = int(info.duration + 0.5);
            const QString t = QString("%1:%2").arg(d / 60).arg(d % 60, 2, 10, QChar('0'));
            QFont f = opt.font;
            f.setPixelSize(11);
            f.setBold(true);
            p->setFont(f);
            const QRectF b(thumb.right() - 50, thumb.bottom() - 26, 42, 19);
            p->setPen(Qt::NoPen);
            p->setBrush(QColor(0, 0, 0, 170));
            p->drawRoundedRect(b, 4, 4);
            p->setPen(Qt::white);
            p->drawText(b, Qt::AlignCenter, t);
        }
        QFont f = opt.font;
        f.setPixelSize(13);
        f.setWeight(QFont::DemiBold);
        p->setFont(f);
        p->setPen(pal.text);
        const QRectF txt(card.left() + 12, thumb.bottom() + 8, card.width() - 24, 20);
        p->drawText(txt, Qt::AlignLeft | Qt::AlignVCenter,
                    QFontMetrics(f).elidedText(QFileInfo(path).completeBaseName(), Qt::ElideMiddle, int(txt.width())));
        f.setPixelSize(12);
        f.setWeight(QFont::Normal);
        p->setFont(f);
        p->setPen(pal.muted);
        const QDateTime when = idx.data(kTimeRole).toDateTime();
        const QString sub = QLocale().toString(when, QLocale::ShortFormat) + "  ·  " +
                            QLocale().formattedDataSize(idx.data(kSizeRole).toLongLong(), 1);
        p->drawText(txt.translated(0, 20), Qt::AlignLeft | Qt::AlignVCenter, sub);
        p->restore();
    }

private:
    // Gerundetes Vorschaubild in genau der Kachelgröße; neu nur, wenn sich Bild oder Größe ändern
    QPixmap roundedThumb(const QString& path, const QPixmap& src, const QSizeF& size, qreal dpr, const QColor& bg) const {
        const QString key = QString("%1|%2|%3x%4|%5").arg(path).arg(src.cacheKey()).arg(size.width()).arg(size.height()).arg(dpr);
        auto it = rounded_.constFind(key);
        if (it != rounded_.constEnd()) return *it;
        QPixmap pm((size * dpr).toSize());
        pm.setDevicePixelRatio(dpr);
        pm.fill(Qt::transparent);
        QPainter q(&pm);
        q.setRenderHint(QPainter::Antialiasing);
        q.setRenderHint(QPainter::SmoothPixmapTransform);
        const QRectF r(QPointF(0, 0), size);
        QPainterPath clip;
        clip.addRoundedRect(r, 9, 9);
        q.setClipPath(clip);
        q.fillRect(r, bg);
        if (!src.isNull()) {
            const QSizeF s = QSizeF(src.size()).scaled(size, Qt::KeepAspectRatioByExpanding);
            q.drawPixmap(QRectF(r.center().x() - s.width() / 2, r.center().y() - s.height() / 2, s.width(), s.height()), src,
                         QRectF(src.rect()));
        }
        q.end();
        if (rounded_.size() > 300) rounded_.clear();  // sehr viele Clips: Speicher begrenzen
        rounded_.insert(key, pm);
        return pm;
    }

    ThumbCache* thumbs_;
    Palette pal_;
    const OpeningHint* opening_;
    mutable QHash<QString, QPixmap> rounded_;
};
}  // namespace

// ---------------------------------------------------------------- Fenster
GalleryWindow::GalleryWindow(Controller* ctl) : ctl_(ctl) {
    setAttribute(Qt::WA_DeleteOnClose);
    setObjectName("root");
    setAttribute(Qt::WA_StyledBackground);  // sonst malt der Stil Acryl das Hintergrundbild nicht
    setWindowTitle("Clipline");
    setWindowIcon(cliplineIcon());
    resize(1060, 700);
    setMinimumSize(640, 440);
    const Palette pal = makePalette(ctl_->config().accent, ctl_->config().dark);

    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(22, 18, 22, 16);
    v->setSpacing(12);

    // Kopfzeile
    auto* head = new QHBoxLayout;
    head->setSpacing(10);
    auto* logo = new QLabel;
    logo->setPixmap(cliplineLogo(40));
    head->addWidget(logo);
    auto* title = new QLabel("Clipline");
    title->setObjectName("h1");
    head->addWidget(title);
    head->addSpacing(8);
    status_ = new QLabel;
    status_->setObjectName("pill");
    head->addWidget(status_);
    head->addStretch();
    auto* save = new QPushButton(icon(Ic::Record, pal.accentText), " " + L("Save clip"));
    save->setObjectName("primary");
    save->setCursor(Qt::PointingHandCursor);
    connect(save, &QPushButton::clicked, ctl_, &Controller::saveClip);
    auto* openDir = new QPushButton(icon(Ic::Folder, pal.text), " " + L("Open folder"));
    connect(openDir, &QPushButton::clicked, this, [this] {
        QDir().mkpath(ctl_->config().clipsDir);
        QDesktopServices::openUrl(QUrl::fromLocalFile(ctl_->config().clipsDir));
    });
    auto* settings = new QPushButton(icon(Ic::Gear, pal.text), QString());
    settings->setToolTip(L("Settings"));
    connect(settings, &QPushButton::clicked, ctl_, &Controller::openSettings);
    head->addWidget(save);
    head->addWidget(openDir);
    head->addWidget(settings);
    v->addLayout(head);

    // Unterzeile: Ordner und Anzahl
    auto* sub = new QHBoxLayout;
    folder_ = new QLabel;
    folder_->setObjectName("muted");
    count_ = new QLabel;
    count_->setObjectName("muted");
    sub->addWidget(folder_);
    sub->addWidget(new QLabel("·"));
    sub->addWidget(count_);
    sub->addStretch();
    shrinkBox_ = new QWidget;
    auto* sb = new QHBoxLayout(shrinkBox_);
    sb->setContentsMargins(0, 0, 0, 0);
    sb->setSpacing(8);
    auto* what = new QLabel(L("Shrinking for Discord…"));
    what->setObjectName("muted");
    sb->addWidget(what);
    shrinkBar_ = new QProgressBar;
    shrinkBar_->setRange(0, 100);
    shrinkBar_->setTextVisible(false);
    shrinkBar_->setFixedSize(140, 8);
    sb->addWidget(shrinkBar_, 0, Qt::AlignVCenter);
    auto* stop = new QPushButton(L("Cancel"));
    stop->setObjectName("flat");
    connect(stop, &QPushButton::clicked, this, [this] { ctl_->shrinker().cancel(); });
    sb->addWidget(stop);
    sub->addWidget(shrinkBox_);
    connect(&ctl_->shrinker(), &Shrinker::progress, this, &GalleryWindow::updateShrink);
    connect(&ctl_->shrinker(), &Shrinker::done, this, &GalleryWindow::updateShrink);
    updateShrink();
    v->addLayout(sub);

    // Raster
    view_ = new QListView;
    view_->setViewMode(QListView::IconMode);
    view_->setResizeMode(QListView::Adjust);
    view_->setMovement(QListView::Static);
    view_->setUniformItemSizes(true);
    view_->setSpacing(0);
    view_->setMouseTracking(true);
    view_->setSelectionMode(QAbstractItemView::SingleSelection);
    view_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    view_->setContextMenuPolicy(Qt::CustomContextMenu);
    view_->setModel(&model_);
    view_->setItemDelegate(new TileDelegate(&thumbs_, pal, &opening_, view_));
    enableSmoothScroll(view_);
    connect(&thumbs_, &ThumbCache::ready, view_->viewport(), qOverload<>(&QWidget::update));
    // Ein Klick öffnet den Clip (Rechtsklick für weitere Aktionen)
    view_->setCursor(Qt::PointingHandCursor);
    connect(view_, &QListView::clicked, this, [this](const QModelIndex& i) { openClip(i.data(kPathRole).toString()); });
    connect(view_, &QListView::customContextMenuRequested, this, &GalleryWindow::contextMenu);
    v->addWidget(view_, 1);

    empty_ = new QLabel;
    empty_->setAlignment(Qt::AlignCenter);
    empty_->setObjectName("muted");
    empty_->setWordWrap(true);
    v->addWidget(empty_, 1);

    reloadTimer_.setSingleShot(true);
    reloadTimer_.setInterval(400);
    connect(&reloadTimer_, &QTimer::timeout, this, &GalleryWindow::reload);
    connect(&watcher_, &QFileSystemWatcher::directoryChanged, &reloadTimer_, qOverload<>(&QTimer::start));
    statusTimer_.setInterval(1000);
    connect(&statusTimer_, &QTimer::timeout, this, &GalleryWindow::updateStatus);
    statusTimer_.start();
    spinTimer_.setInterval(16);  // Ladekreis flüssig drehen, nur solange er zu sehen ist
    connect(&spinTimer_, &QTimer::timeout, this, [this] {
        if (!opening_.active()) {
            spinTimer_.stop();
            opening_.path.clear();
        }
        view_->viewport()->update();
    });
    // Rest von 1.5.3 (dauerhaftes "Geöffnet"-Schild, ersetzt durch den kurzen Ladekreis)
    QFile::remove(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/opened.ini");
    reload();
    updateStatus();
}

void GalleryWindow::reload() {
    const QString dir = ctl_->config().clipsDir;
    QDir().mkpath(dir);
    if (!watcher_.directories().contains(dir)) {
        if (!watcher_.directories().isEmpty()) watcher_.removePaths(watcher_.directories());
        watcher_.addPath(dir);
    }
    const QString keep = selected();
    // Nur ändern, was sich geändert hat: Bei vielen Clips baute die Liste sonst nach jedem Speichern alles neu auf und
    // sprang nach oben
    const QFileInfoList files = QDir(dir).entryInfoList({"*.mp4", "*.mkv", "*.mov"}, QDir::Files, QDir::Time);
    QSet<QString> there;
    for (const QFileInfo& fi : files) there.insert(fi.absoluteFilePath());
    for (int row = model_.rowCount() - 1; row >= 0; --row)
        if (!there.contains(model_.item(row)->data(kPathRole).toString())) model_.removeRow(row);
    auto fill = [](QStandardItem* it, const QFileInfo& fi) {
        it->setData(fi.absoluteFilePath(), kPathRole);
        it->setData(fi.size(), kSizeRole);
        it->setData(fi.lastModified(), kTimeRole);
        it->setToolTip(fi.fileName());
        it->setEditable(false);
    };
    for (int row = 0; row < files.size(); ++row) {
        const QFileInfo& fi = files[row];
        const QString path = fi.absoluteFilePath();
        QStandardItem* it = row < model_.rowCount() ? model_.item(row) : nullptr;
        if (it && it->data(kPathRole).toString() == path) {
            if (it->data(kSizeRole).toLongLong() != fi.size() || it->data(kTimeRole).toDateTime() != fi.lastModified()) {
                thumbs_.forget(path);
                fill(it, fi);
            }
            continue;
        }
        // Neu oder verschoben (umbenannt, Zeit geändert): an der richtigen Stelle einsetzen
        for (int r = row + 1; r < model_.rowCount(); ++r)
            if (model_.item(r)->data(kPathRole).toString() == path) {
                model_.removeRow(r);
                break;
            }
        it = new QStandardItem;
        fill(it, fi);
        model_.insertRow(row, it);
        if (path == keep) view_->setCurrentIndex(model_.indexFromItem(it));
    }
    folder_->setText(QDir::toNativeSeparators(dir));
    count_->setText(files.size() == 1 ? L("1 clip") : L("%1 clips").arg(files.size()));
    const bool none = files.isEmpty();
    view_->setVisible(!none);
    empty_->setVisible(none);
    empty_->setText(QString("<div style='font-size:20px;font-weight:650'>%1</div><div style='margin-top:8px'>%2</div>")
                        .arg(L("No clips yet"),
                             L("Press %1 and the last %2 are saved here.")
                                 .arg("<b>" + ctl_->keyText(ctl_->config().hotkey) + "</b>",
                                      fmtDuration(ctl_->config().clipSeconds))));
}

void GalleryWindow::updateShrink() {
    shrinkBox_->setVisible(ctl_->shrinker().busy());
    shrinkBar_->setValue(ctl_->shrinker().percent());
}

void GalleryWindow::updateStatus() {
    const Recorder& r = ctl_->recorder();
    const QString key = ctl_->keyText(ctl_->config().hotkey);
    QString dot, text;
    if (!r.wanted() && !Controller::noRecord) {
        dot = "#8d93a6";
        text = L("Paused");
    } else if (!r.running() && !Controller::noRecord) {
        dot = "#f5b400";
        text = L("Starting…");
    } else if (r.tooSlow() && !Controller::noRecord) {
        // Aufnahme kommt nicht hinterher: sichtbar machen statt still ruckelnde Clips
        dot = "#f5b400";
        text = L("Too slow: %1 of %2 fps").arg(int(std::lround(r.measuredFps()))).arg(r.targetFps()) + " · " + key;
    } else {
        dot = "#ff2d55";
        text = L("Recording") + " · " + L("last %1").arg(fmtDuration(ctl_->config().clipSeconds)) + " · " + key;
    }
    status_->setText(QString("<span style='color:%1'>●</span>&nbsp; %2").arg(dot, text));
}

QString GalleryWindow::selected() const {
    const QModelIndex i = view_->currentIndex();
    return i.isValid() && view_->selectionModel()->isSelected(i) ? i.data(kPathRole).toString() : QString();
}

void GalleryWindow::showOpening(const QString& path) {
    opening_.path = path;
    opening_.clock.start();
    spinTimer_.start();
    view_->viewport()->repaint();
}

void GalleryWindow::openClip(const QString& path) {
    if (path.isEmpty()) return;
    showOpening(path);
    // Erst den grauen Ladekreis zeigen, dann den Player starten (das kann einen Moment hängen)
    QTimer::singleShot(40, this, [path] { QDesktopServices::openUrl(QUrl::fromLocalFile(path)); });
}

void GalleryWindow::contextMenu(const QPoint& pos) {
    const QModelIndex idx = view_->indexAt(pos);
    if (!idx.isValid()) return;
    view_->setCurrentIndex(idx);
    const QString path = idx.data(kPathRole).toString();
    const Palette pal = makePalette(ctl_->config().accent, ctl_->config().dark);
    QMenu m(this);
    m.addAction(icon(Ic::Play, pal.text), L("Play"), this, [this, path] { openClip(path); });
    m.addAction(icon(Ic::Reveal, pal.text), L("Show in folder"), this, [path] { revealInFolder(path); });
    // Verkleinern und zum Einfügen in die Zwischenablage legen. Die Größen sind die Grenzen von Discord.
    QMenu* small = m.addMenu(L("Shrink for Discord"));
    small->setEnabled(!ctl_->shrinker().busy());
    for (const auto& [mb, text] : {std::pair<int, QString>{10, "10 MB"}, {50, "50 MB (Nitro Basic)"}, {500, "500 MB (Nitro)"}})
        small->addAction(text, this, [this, path, mb = mb] { ctl_->shrinker().start(path, mb); });
    m.addSeparator();
    m.addAction(icon(Ic::Rename, pal.text), L("Rename…"), this, [this, path] {
        QFileInfo fi(path);
        bool ok = false;
        const QString n = QInputDialog::getText(this, L("Rename clip"), L("New name:"), QLineEdit::Normal,
                                                fi.completeBaseName(), &ok).trimmed();
        if (ok && !n.isEmpty() && n != fi.completeBaseName()) {
            QFile::rename(path, fi.dir().filePath(n + "." + fi.suffix()));
            reload();
        }
    });
    m.addAction(icon(Ic::Trash, pal.text), L("Move to trash"), this, [this, path] {
        if (QMessageBox::question(this, "Clipline", L("Move \"%1\" to the trash?").arg(QFileInfo(path).fileName())) ==
            QMessageBox::Yes) {
            QFile::moveToTrash(path);
            reload();
        }
    });
    m.exec(view_->viewport()->mapToGlobal(pos));
}

void GalleryWindow::closeEvent(QCloseEvent* e) {
    ctl_->galleryClosed();
    QWidget::closeEvent(e);
}
