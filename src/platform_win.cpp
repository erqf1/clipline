// Windows: Bildschirme (DXGI), Hotkey (RegisterHotKey), Autostart (Run-Key), Systemton (WASAPI-Loopback)
#include <QAbstractNativeEventFilter>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QKeySequence>
#include <QProcess>
#include <QRegularExpression>
#include <QSettings>
#include <QUuid>
#include <QMap>
#include "avtimeline.h"
#include "i18n.h"
#include "platform.h"
extern "C" {
#include "rnnoise.h"
}

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <audioclient.h>
#include <dxgi.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <propsys.h>
#include <ks.h>
#include <ksmedia.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

static const PROPERTYKEY PKEY_Device_FriendlyName = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};

// ---------------------------------------------------------------- Bildschirme
namespace {
struct EnumCtx { QList<Monitor> list; };

BOOL CALLBACK monitorProc(HMONITOR hm, HDC, LPRECT, LPARAM lp) {
    auto* ctx = reinterpret_cast<EnumCtx*>(lp);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hm, &mi)) return TRUE;
    Monitor m;
    m.id = QString::fromWCharArray(mi.szDevice);
    m.rect = QRect(mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                   mi.rcMonitor.bottom - mi.rcMonitor.top);
    m.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1)
        m.refresh = dm.dmDisplayFrequency;
    ctx->list.append(m);
    return TRUE;
}
}  // namespace

// Echte Monitornamen ("DELL U2720Q") aus der Windows-Anzeigekonfiguration, Schlüssel = \\.\DISPLAYn
static QMap<QString, QString> friendlyMonitorNames() {
    QMap<QString, QString> out;
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS) return out;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr) != ERROR_SUCCESS) return out;
    for (UINT32 i = 0; i < np; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME src{};
        src.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        src.header.size = sizeof(src);
        src.header.adapterId = paths[i].sourceInfo.adapterId;
        src.header.id = paths[i].sourceInfo.id;
        DISPLAYCONFIG_TARGET_DEVICE_NAME tgt{};
        tgt.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
        tgt.header.size = sizeof(tgt);
        tgt.header.adapterId = paths[i].targetInfo.adapterId;
        tgt.header.id = paths[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&src.header) != ERROR_SUCCESS || DisplayConfigGetDeviceInfo(&tgt.header) != ERROR_SUCCESS) continue;
        QString name = QString::fromWCharArray(tgt.monitorFriendlyDeviceName).trimmed();
        if (name.isEmpty() && (tgt.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INTERNAL ||
                               tgt.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EMBEDDED ||
                               tgt.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_UDI_EMBEDDED))
            name = L("Built-in display");
        if (!name.isEmpty()) out[QString::fromWCharArray(src.viewGdiDeviceName)] = name;
    }
    return out;
}

QList<Monitor> listMonitors() {
    EnumCtx ctx;
    EnumDisplayMonitors(nullptr, nullptr, monitorProc, reinterpret_cast<LPARAM>(&ctx));

    // ddagrab nutzt die Ausgänge des Standard-Adapters (Adapter 0)
    IDXGIFactory1* factory = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) {
        IDXGIAdapter1* adapter = nullptr;
        if (SUCCEEDED(factory->EnumAdapters1(0, &adapter))) {
            IDXGIOutput* out = nullptr;
            for (UINT i = 0; adapter->EnumOutputs(i, &out) != DXGI_ERROR_NOT_FOUND; ++i) {
                DXGI_OUTPUT_DESC desc{};
                if (SUCCEEDED(out->GetDesc(&desc))) {
                    const QString dev = QString::fromWCharArray(desc.DeviceName);
                    for (Monitor& m : ctx.list)
                        if (m.id == dev) m.ddaIndex = int(i);
                }
                out->Release();
            }
            adapter->Release();
        }
        factory->Release();
    }

    std::sort(ctx.list.begin(), ctx.list.end(), [](const Monitor& a, const Monitor& b) {
        if (a.primary != b.primary) return a.primary;
        return a.rect.x() < b.rect.x();
    });
    const QMap<QString, QString> names = friendlyMonitorNames();
    for (int i = 0; i < ctx.list.size(); ++i) {
        Monitor& m = ctx.list[i];
        const QString model = names.value(m.id, L("Screen %1").arg(i + 1));
        m.name = QString("%1 · %2 · %3×%4 · %5 Hz").arg(i + 1).arg(model).arg(m.rect.width()).arg(m.rect.height()).arg(int(m.refresh));
        if (m.primary) m.name += " · " + L("main screen");
    }
    return ctx.list;
}

// ---------------------------------------------------------------- Mikrofone (DirectShow via ffmpeg)
QStringList listMicrophones() {
    QStringList out;
    const bool comInit = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    IMMDeviceEnumerator* en = nullptr;
    IMMDeviceCollection* list = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                   reinterpret_cast<void**>(&en))) &&
        SUCCEEDED(en->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &list))) {
        UINT n = 0;
        list->GetCount(&n);
        for (UINT i = 0; i < n; ++i) {
            IMMDevice* dev = nullptr;
            IPropertyStore* props = nullptr;
            PROPVARIANT v;
            PropVariantInit(&v);
            if (SUCCEEDED(list->Item(i, &dev)) && SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props)) &&
                SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR)
                out << QString::fromWCharArray(v.pwszVal);
            PropVariantClear(&v);
            if (props) props->Release();
            if (dev) dev->Release();
        }
    }
    if (list) list->Release();
    if (en) en->Release();
    if (comInit) CoUninitialize();
    return out;
}

bool systemAudioSupported() { return true; }

// ---------------------------------------------------------------- Autostart
bool setAutostart(bool on) {
    QSettings run("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Run", QSettings::NativeFormat);
    if (on) {
        const QString exe = QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
        run.setValue("Clipline", QString("\"%1\" --background").arg(exe));
    } else {
        run.remove("Clipline");
    }
    run.sync();
    return run.status() == QSettings::NoError;
}

// ---------------------------------------------------------------- Ton beim Speichern
// Kurzer, weicher Zwei-Ton (synthetisiert, als WAV im Speicher)
static std::vector<char> twoTone(double f1, double f2, double secs) {
    const int rate = 44100;
    const int n = int(rate * secs);
    std::vector<int16_t> s(n);
    for (int i = 0; i < n; ++i) {
        const double t = double(i) / rate;
        const double f = t < 0.07 ? f1 : f2;
        const double env = std::exp(-t * 18.0) * std::min(1.0, t * 400.0);
        s[i] = int16_t(std::sin(2 * 3.14159265 * f * t) * env * 9000);
    }
    std::vector<char> w(44 + n * 2);
    auto put32 = [&](int off, uint32_t v) { memcpy(&w[off], &v, 4); };
    auto put16 = [&](int off, uint16_t v) { memcpy(&w[off], &v, 2); };
    memcpy(&w[0], "RIFF", 4); put32(4, uint32_t(36 + n * 2)); memcpy(&w[8], "WAVEfmt ", 8);
    put32(16, 16); put16(20, 1); put16(22, 1); put32(24, rate); put32(28, rate * 2); put16(32, 2); put16(34, 16);
    memcpy(&w[36], "data", 4); put32(40, uint32_t(n * 2));
    memcpy(&w[44], s.data(), n * 2);
    return w;
}

void playSaveSound() {
    static const std::vector<char> wav = twoTone(880.0, 1318.5, 0.18);  // hell, aufwärts
    PlaySoundA(wav.data(), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

void playErrorSound() {
    static const std::vector<char> wav = twoTone(392.0, 261.6, 0.22);  // tief, abwärts
    PlaySoundA(wav.data(), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

// ---------------------------------------------------------------- Globaler Hotkey
namespace {
UINT vkFor(int key, bool keypad) {
    if (keypad) {
        if (key >= Qt::Key_0 && key <= Qt::Key_9) return UINT(VK_NUMPAD0 + (key - Qt::Key_0));
        switch (key) {
        case Qt::Key_Plus: return VK_ADD;
        case Qt::Key_Minus: return VK_SUBTRACT;
        case Qt::Key_Asterisk: return VK_MULTIPLY;
        case Qt::Key_Slash: return VK_DIVIDE;
        case Qt::Key_Period: case Qt::Key_Comma: return VK_DECIMAL;
        case Qt::Key_Enter: case Qt::Key_Return: return VK_RETURN;
        default: break;
        }
    }
    if (key >= Qt::Key_A && key <= Qt::Key_Z) return UINT('A' + (key - Qt::Key_A));
    if (key >= Qt::Key_0 && key <= Qt::Key_9) return UINT('0' + (key - Qt::Key_0));
    if (key >= Qt::Key_F1 && key <= Qt::Key_F24) return UINT(VK_F1 + (key - Qt::Key_F1));
    switch (key) {
    case Qt::Key_Return: case Qt::Key_Enter: return VK_RETURN;
    case Qt::Key_Backspace: return VK_BACK;
    case Qt::Key_Tab: case Qt::Key_Backtab: return VK_TAB;
    case Qt::Key_CapsLock: return VK_CAPITAL;
    case Qt::Key_NumLock: return VK_NUMLOCK;
    case Qt::Key_Escape: return VK_ESCAPE;
    case Qt::Key_Left: return VK_LEFT;
    case Qt::Key_Right: return VK_RIGHT;
    case Qt::Key_Up: return VK_UP;
    case Qt::Key_Down: return VK_DOWN;
    case Qt::Key_Menu: return VK_APPS;
    case Qt::Key_Plus: return VK_OEM_PLUS;
    case Qt::Key_Minus: return VK_OEM_MINUS;
    case Qt::Key_Comma: return VK_OEM_COMMA;
    case Qt::Key_Period: return VK_OEM_PERIOD;
    case Qt::Key_MediaPlay: case Qt::Key_MediaPause: case Qt::Key_MediaTogglePlayPause: return VK_MEDIA_PLAY_PAUSE;
    case Qt::Key_MediaNext: return VK_MEDIA_NEXT_TRACK;
    case Qt::Key_MediaPrevious: return VK_MEDIA_PREV_TRACK;
    case Qt::Key_MediaStop: return VK_MEDIA_STOP;
    case Qt::Key_Space: return VK_SPACE;
    case Qt::Key_Print: return VK_SNAPSHOT;
    case Qt::Key_Pause: return VK_PAUSE;
    case Qt::Key_Insert: return VK_INSERT;
    case Qt::Key_Delete: return VK_DELETE;
    case Qt::Key_Home: return VK_HOME;
    case Qt::Key_End: return VK_END;
    case Qt::Key_PageUp: return VK_PRIOR;
    case Qt::Key_PageDown: return VK_NEXT;
    case Qt::Key_ScrollLock: return VK_SCROLL;
    default: return 0;
    }
}

class HotkeyFilter : public QAbstractNativeEventFilter {
public:
    std::function<bool(int)> onHotkey;  // true = war unser Hotkey
    bool nativeEventFilter(const QByteArray&, void* message, qintptr*) override {
        MSG* msg = static_cast<MSG*>(message);
        // Nur die eigene Hotkey-ID schlucken - sonst bekäme ein zweiter Hotkey (Mikro stumm) nie etwas ab
        return msg->message == WM_HOTKEY && onHotkey && onHotkey(int(msg->wParam));
    }
};
}  // namespace

struct GlobalHotkey::Impl {
    HotkeyFilter filter;
    int id = 0;                 // erste von 8 IDs: genaue Kombination + bis zu 7 mit zusätzlichem Strg/Alt/Shift
    std::vector<int> ids;       // tatsächlich eingetragen
};

GlobalHotkey::GlobalHotkey(QObject* parent) : QObject(parent), d(new Impl) {
    static int counter = 0x4C50;
    counter += 8;
    d->id = counter;
    d->filter.onHotkey = [this](int id) {
        if (std::find(d->ids.begin(), d->ids.end(), id) == d->ids.end()) return false;
        emit activated();
        return true;
    };
    QCoreApplication::instance()->installNativeEventFilter(&d->filter);
}

GlobalHotkey::~GlobalHotkey() {
    clear();
    QCoreApplication::instance()->removeNativeEventFilter(&d->filter);
}

bool GlobalHotkey::supported() { return true; }

bool GlobalHotkey::set(const QString& sequence) {
    clear();
    const QKeySequence seq(sequence);
    if (seq.isEmpty()) return false;
    const QKeyCombination kc = seq[0];
    const UINT vk = vkFor(kc.key(), kc.keyboardModifiers() & Qt::KeypadModifier);
    if (!vk) return false;
    auto modsFor = [](Qt::KeyboardModifiers m) {
        UINT mods = MOD_NOREPEAT;
        if (m & Qt::ControlModifier) mods |= MOD_CONTROL;
        if (m & Qt::AltModifier) mods |= MOD_ALT;
        if (m & Qt::ShiftModifier) mods |= MOD_SHIFT;
        if (m & Qt::MetaModifier) mods |= MOD_WIN;
        return mods;
    };
    if (!RegisterHotKey(nullptr, d->id, modsFor(kc.keyboardModifiers()), vk)) return false;
    d->ids.push_back(d->id);
    // Auch mit zusätzlich gedrücktem Strg/Alt/Shift auslösen (z. B. Shift beim Laufen im Spiel). Wenn ein anderes
    // Programm eine dieser Kombinationen schon hat, bleibt sie eben bei ihm.
    int next = d->id + 1;
    for (const Qt::KeyboardModifiers extra : tolerantModifiers(kc)) {
        if (RegisterHotKey(nullptr, next, modsFor(extra), vk)) d->ids.push_back(next);
        ++next;
    }
    return true;
}

void GlobalHotkey::clear() {
    for (int id : d->ids) UnregisterHotKey(nullptr, id);
    d->ids.clear();
}

// ---------------------------------------------------------------- Ton: WASAPI (Systemton + Mikrofon) -> Mischer -> Named Pipe -> ffmpeg
namespace {
constexpr int kRate = 48000;

template <class T> void release(T*& p) {
    if (p) p->Release();
    p = nullptr;
}

// Mikrofon über den Anzeigenamen finden (derselbe Name wie früher bei DirectShow)
IMMDevice* findCaptureDevice(IMMDeviceEnumerator* en, const QString& name) {
    IMMDeviceCollection* list = nullptr;
    if (FAILED(en->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &list))) return nullptr;
    IMMDevice* found = nullptr;
    IMMDevice* prefix = nullptr;  // alte DirectShow-Namen waren manchmal gekürzt
    UINT n = 0;
    list->GetCount(&n);
    for (UINT i = 0; i < n && !found; ++i) {
        IMMDevice* dev = nullptr;
        if (FAILED(list->Item(i, &dev))) continue;
        IPropertyStore* props = nullptr;
        PROPVARIANT v;
        PropVariantInit(&v);
        QString devName;
        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props)) && SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &v)) &&
            v.vt == VT_LPWSTR)
            devName = QString::fromWCharArray(v.pwszVal);
        PropVariantClear(&v);
        release(props);
        if (devName == name) {
            found = dev;
        } else if (!prefix && !devName.isEmpty() && (devName.startsWith(name) || name.startsWith(devName))) {
            prefix = dev;
        } else {
            dev->Release();
        }
    }
    list->Release();
    if (found) {
        release(prefix);
        return found;
    }
    return prefix;
}

// Eine WASAPI-Aufnahme (Loopback oder Mikrofon), gewandelt in Stereo-float mit 48 kHz
struct Capture {
    IAudioClient* client = nullptr;
    IAudioCaptureClient* cap = nullptr;
    int ch = 2, rate = kRate, bits = 32, bpf = 8;
    bool isFloat = true;
    std::vector<float> in;  // gewandelte Stereo-Frames vor dem Umrechnen der Abtastrate
    double pos = 0;         // Leseposition für die Abtastraten-Umrechnung

    bool open(IMMDevice* dev, bool loopback) {
        WAVEFORMATEX* wf = nullptr;
        bool ok = SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client))) &&
                  SUCCEEDED(client->GetMixFormat(&wf));
        if (ok) {
            ch = wf->nChannels;
            rate = int(wf->nSamplesPerSec);
            bits = wf->wBitsPerSample;
            bpf = wf->nBlockAlign;
            isFloat = wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
                      (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
                       reinterpret_cast<WAVEFORMATEXTENSIBLE*>(wf)->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
            ok = SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, loopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0, 2000000, 0,
                                              wf, nullptr)) &&
                 SUCCEEDED(client->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&cap))) &&
                 SUCCEEDED(client->Start());
        }
        if (wf) CoTaskMemFree(wf);
        if (!ok) close();
        return ok;
    }
    void close() {
        if (client) client->Stop();
        release(cap);
        release(client);
    }
    float sample(const BYTE* p) const {
        if (isFloat && bits == 32) return *reinterpret_cast<const float*>(p);
        if (bits == 16) return *reinterpret_cast<const int16_t*>(p) / 32768.f;
        if (bits == 24) return float(int32_t((uint32_t(p[0]) << 8) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 24))) / 2147483648.f;
        return *reinterpret_cast<const int32_t*>(p) / 2147483648.f;
    }
    // Mehrkanal -> Stereo: vorne links/rechts, Mitte zu beiden, hintere/seitliche Kanäle leiser dazu (LFE weglassen)
    void toStereo(const BYTE* data, UINT32 frames, bool silent) {
        const int step = bits / 8;
        const size_t base = in.size();
        in.resize(base + size_t(frames) * 2, 0.f);
        if (silent) return;
        for (UINT32 f = 0; f < frames; ++f) {
            const BYTE* fr = data + size_t(f) * bpf;
            float l = sample(fr), r = ch > 1 ? sample(fr + step) : l;
            if (ch >= 3) {
                const float c = sample(fr + 2 * step) * 0.707f;
                l += c;
                r += c;
            }
            for (int k = 4; k < ch; ++k) (k % 2 == 0 ? l : r) += sample(fr + k * step) * 0.5f;
            in[base + f * 2] = l;
            in[base + f * 2 + 1] = r;
        }
    }
    // Alles Verfügbare lesen, je Paket als Stereo 48 kHz an sink(samples, qpc) geben. qpc = Zeitpunkt des ersten
    // Samples in 100-ns-Schritten auf der Uhr von QueryPerformanceCounter, 0 = der Treiber kennt ihn nicht.
    template <class Sink>
    bool readTimed(Sink sink) {
        if (!cap) return false;
        UINT32 next = 0;
        std::vector<float> out;
        while (SUCCEEDED(cap->GetNextPacketSize(&next)) && next > 0) {
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            UINT64 devPos = 0, qpc = 0;
            if (FAILED(cap->GetBuffer(&data, &frames, &flags, &devPos, &qpc))) return false;
            if (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) qpc = 0;
            // Reste vom letzten Paket (Umrechnen der Abtastrate) liegen zeitlich davor
            const double before = in.size() / 2 - pos;
            toStereo(data, frames, flags & AUDCLNT_BUFFERFLAGS_SILENT);
            cap->ReleaseBuffer(frames);
            out.clear();
            resample(out);
            if (!out.empty()) sink(out, qpc ? qpc - UINT64(std::max(0.0, before) * 1e7 / rate) : 0);
        }
        return true;
    }
    // Alles Verfügbare lesen und als Stereo 48 kHz an out anhängen (Pegelanzeige, Mikrofon-Test)
    bool read(std::vector<float>& out) {
        return readTimed([&out](const std::vector<float>& s, UINT64) { out.insert(out.end(), s.begin(), s.end()); });
    }
    void resample(std::vector<float>& out) {
        if (rate == kRate) {
            out.swap(in);
            in.clear();
            return;
        }
        // Lineare Umrechnung der Abtastrate (z. B. 44,1 kHz Mikrofon)
        const double step = double(rate) / kRate;
        const size_t n = in.size() / 2;
        while (pos + 1 < double(n)) {
            const size_t i = size_t(pos);
            const float f = float(pos - double(i));
            out.push_back(in[i * 2] * (1 - f) + in[i * 2 + 2] * f);
            out.push_back(in[i * 2 + 1] * (1 - f) + in[i * 2 + 3] * f);
            pos += step;
        }
        const size_t used = std::min(size_t(pos), n);
        in.erase(in.begin(), in.begin() + used * 2);
        pos -= double(used);
    }
};

float rmsDb(const float* s, size_t n) {
    if (!n) return -90.f;
    double sum = 0;
    for (size_t i = 0; i < n; ++i) sum += double(s[i]) * s[i];
    return float(std::max(-90.0, 20.0 * std::log10(std::sqrt(sum / double(n)) + 1e-9)));
}

constexpr size_t kBlock = 480;  // 10 ms bei 48 kHz - genau die Blockgröße von RNNoise

// Mikrofon-Kette: Mono -> RNNoise (Rauschen weg, erkennt Sprache) -> Klick-Dämpfer -> Sperre -> Lautstärke -> Stereo.
// 10 ms Vorschau (ein Block Verzögerung), damit kurze Klicks von Wortanfängen unterschieden werden können.
struct MicChain {
    static constexpr size_t kSubLen = 96, kSub = kBlock / kSubLen;  // 2-ms-Stücke für die Klick-Erkennung
    DenoiseState* rnn = rnnoise_create();
    std::vector<float> pending;   // Mono-Samples, die noch keinen ganzen Block ergeben
    float prev[kBlock] = {};      // vorheriger Block (wird mit dem aktuellen als Vorschau ausgegeben)
    float prevVad = 0.f;
    bool havePrev = false;
    float hist[3 * kSub] = {};    // Energien: vorvoriger, voriger, aktueller Block
    float clickGain = 1.f;
    float gain = 0.f;             // Sperre: aktuelle Öffnung 0..1 (weich geregelt)
    int hold = 0, voiceHold = 0;  // Haltezeiten, damit Wortenden bleiben
    float levelDb = -90.f;        // Pegel nach der Unterdrückung (für die Anzeige)

    MicChain() = default;
    MicChain(const MicChain&) = delete;
    ~MicChain() { rnnoise_destroy(rnn); }

    static void energies(const float* s, float* e) {
        for (size_t j = 0; j < kSub; ++j) {
            double sum = 0;
            for (size_t k = 0; k < kSubLen; ++k) sum += double(s[j * kSubLen + k]) * s[j * kSubLen + k];
            e[j] = float(sum / kSubLen) + 1e-12f;
        }
    }

    // Tastatur/Maus: kurze Spitzen, deutlich lauter als die 20 ms drumherum -> auf deren Pegel herunterregeln.
    // Sprache ist über 20 ms gleichmäßiger, Wortanfänge bleiben laut -> der Median steigt mit, nichts wird gedämpft.
    void declick(float* s) {
        for (size_t j = 0; j < kSub; ++j) {
            float win[2 * kSub + 1];
            std::copy(hist + j, hist + j + 2 * kSub + 1, win);  // ±10 ms um das Stück
            std::nth_element(win, win + kSub, win + 2 * kSub + 1);
            const float med = win[kSub], e = hist[kSub + j];
            const float target = e > med * 5.f ? std::sqrt(med * 2.f / e) : 1.f;
            for (size_t k = 0; k < kSubLen; ++k) {
                const float g = k < 16 ? clickGain + (target - clickGain) * float(k + 1) / 16.f : target;
                s[j * kSubLen + k] *= g;
            }
            clickGain = target;
        }
    }

    // So viele Frames hinkt die Ausgabe hinter der Eingabe her (angefangener Block + Vorschau-Block)
    size_t latency() const { return pending.size() + (havePrev ? kBlock : 0); }

    // in: Stereo 48 kHz; hängt das Ergebnis als Stereo an out an
    void process(const std::vector<float>& in, std::vector<float>& out, const MicTuning& t) {
        for (size_t i = 0; i + 1 < in.size(); i += 2) pending.push_back(0.5f * (in[i] + in[i + 1]));
        const size_t blocks = pending.size() / kBlock;
        const float attack = 1.f - std::exp(-1.f / (0.005f * kRate)), release = 1.f - std::exp(-1.f / (0.08f * kRate));
        const float vol = t.muted ? 0.f : std::clamp(t.micVolume, 0, 200) / 100.f;
        const bool gateOff = t.gateDb <= -80;
        float frame[kBlock];
        for (size_t b = 0; b < blocks; ++b) {
            float* s = pending.data() + b * kBlock;
            float vad = 1.f;
            if (t.denoise) {
                // RNNoise rechnet im 16-Bit-Wertebereich und liefert nebenbei die Sprach-Wahrscheinlichkeit
                for (size_t k = 0; k < kBlock; ++k) frame[k] = s[k] * 32768.f;
                vad = rnnoise_process_frame(rnn, frame, frame);
                for (size_t k = 0; k < kBlock; ++k) s[k] = frame[k] / 32768.f;
            }
            std::copy(hist + kSub, hist + 3 * kSub, hist);
            energies(s, hist + 2 * kSub);
            if (!havePrev) {  // erster Block: nur merken (Vorschau fehlt noch)
                std::copy(s, s + kBlock, prev);
                prevVad = vad;
                havePrev = true;
                continue;
            }
            if (t.denoise) declick(prev);
            levelDb = rmsDb(prev, kBlock);
            // Sperre offen, solange gesprochen wird (RNNoise) und es lauter als die Schwelle ist
            if (prevVad > 0.5f) voiceHold = kRate * 3 / 10;
            const bool voice = !t.denoise || voiceHold > 0;
            if (voice && (gateOff || levelDb > float(t.gateDb))) hold = kRate / 4;
            const float target = hold > 0 ? 1.f : 0.f;
            hold -= int(kBlock);
            voiceHold -= int(kBlock);
            for (size_t k = 0; k < kBlock; ++k) {
                gain += (target - gain) * (target > gain ? attack : release);
                const float v = prev[k] * gain * vol;
                out.push_back(v);
                out.push_back(v);
            }
            std::copy(s, s + kBlock, prev);
            prevVad = vad;
        }
        pending.erase(pending.begin(), pending.begin() + blocks * kBlock);
    }
};

}  // namespace

struct SystemAudioPipe::Impl {
    QString name;
    std::thread thread;
    std::atomic<bool> stop{false};
    HANDLE pipe = INVALID_HANDLE_VALUE;
    LONGLONG qpc0 = 0;  // Nullpunkt der Zeitachse (QueryPerformanceCounter)
    // Der Mischer schreibt nie selbst in die Pipe: Liest ffmpeg kurz nicht (überlasteter PC), liefe sonst der Puffer der
    // Soundkarte über und es fehlte Ton
    std::thread writer;
    std::mutex qm;
    std::condition_variable qcv;
    std::deque<std::vector<float>> queue;
    size_t queued = 0;
    std::atomic<bool> broken{false};
    bool system = false;
    QString mic;
    // Live änderbar (Einstellungen, Mute-Hotkey) - der Mischer liest sie in jeder Runde
    std::atomic<int> gateDb{-45}, micVolume{100}, systemVolume{100};
    std::atomic<bool> denoise{true}, muted{false};
    MicTuning tuning() const {
        MicTuning t;
        t.gateDb = gateDb;
        t.micVolume = micVolume;
        t.systemVolume = systemVolume;
        t.denoise = denoise;
        t.muted = muted;
        return t;
    }
};

SystemAudioPipe::SystemAudioPipe() : d(new Impl) {}
SystemAudioPipe::~SystemAudioPipe() { stop(); }

QString SystemAudioPipe::pipePath() const { return d->name; }

void SystemAudioPipe::setTuning(const MicTuning& t) {
    d->gateDb = t.gateDb;
    d->micVolume = t.micVolume;
    d->systemVolume = t.systemVolume;
    d->denoise = t.denoise;
    d->muted = t.muted;
}

bool SystemAudioPipe::prepare(bool systemSound, const QString& mic, const MicTuning& tuning) {
    const bool comInit = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    IMMDeviceEnumerator* en = nullptr;
    bool haveSys = false, haveMic = false;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                   reinterpret_cast<void**>(&en)))) {
        if (systemSound) {
            IMMDevice* dev = nullptr;
            haveSys = SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev));
            release(dev);
        }
        if (!mic.isEmpty()) {
            IMMDevice* dev = findCaptureDevice(en, mic);
            haveMic = dev != nullptr;
            release(dev);
        }
    }
    release(en);
    if (comInit) CoUninitialize();
    d->system = haveSys;
    d->mic = haveMic ? mic : QString();
    setTuning(tuning);
    if (!haveSys && !haveMic) return false;
    d->name = QString("\\\\.\\pipe\\clipline_audio_%1").arg(QUuid::createUuid().toString(QUuid::Id128));
    return true;
}

double SystemAudioPipe::start() {
    stop();
    LARGE_INTEGER q0;
    QueryPerformanceCounter(&q0);
    const double wall0 = QDateTime::currentMSecsSinceEpoch() / 1000.0;
    if (d->name.isEmpty()) return wall0;
    d->qpc0 = q0.QuadPart;
    d->stop = false;
    d->broken = false;
    d->queue.clear();
    d->queued = 0;
    d->pipe = CreateNamedPipeW(reinterpret_cast<const wchar_t*>(d->name.utf16()), PIPE_ACCESS_OUTBOUND,
                               PIPE_TYPE_BYTE | PIPE_WAIT, 1, 1 << 20, 0, 0, nullptr);
    if (d->pipe == INVALID_HANDLE_VALUE) return wall0;
    Impl* s = d.get();
    d->writer = std::thread([s] {
        if (!ConnectNamedPipe(s->pipe, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) {
            s->broken = true;
            return;
        }
        while (!s->stop) {
            std::vector<float> part;
            {
                std::unique_lock<std::mutex> l(s->qm);
                s->qcv.wait(l, [s] { return s->stop || !s->queue.empty(); });
                if (s->stop) break;
                part.swap(s->queue.front());
                s->queue.pop_front();
                s->queued -= part.size();
            }
            DWORD w = 0;
            if (!WriteFile(s->pipe, part.data(), DWORD(part.size() * sizeof(float)), &w, nullptr)) break;
        }
        s->broken = true;
    });
    d->thread = std::thread([s] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        IMMDeviceEnumerator* en = nullptr;
        Capture sys, mic;
        bool haveSys = false, haveMic = false;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                       reinterpret_cast<void**>(&en)))) {
            if (s->system) {
                IMMDevice* dev = nullptr;
                if (SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) haveSys = sys.open(dev, true);
                release(dev);
            }
            if (!s->mic.isEmpty()) {
                IMMDevice* dev = findCaptureDevice(en, s->mic);
                if (dev) haveMic = mic.open(dev, false);
                release(dev);
            }
        }
        MicChain chain;

        // Ausgabe im Takt der Uhr, ~60 ms hinter der Echtzeit: bis dahin haben beide Geräte geliefert. Jedes Paket landet
        // an dem Zeitpunkt, zu dem das Gerät es aufgenommen hat; was fehlt, ist Stille (Loopback liefert nichts,
        // solange nichts abgespielt wird).
        const int64_t delay = kRate * 60 / 1000;
        TimedTrack sysT, micT;
        std::vector<float> micOut, out;
        LARGE_INTEGER freq, now;
        QueryPerformanceFrequency(&freq);
        auto posNow = [&] {
            QueryPerformanceCounter(&now);
            const LONGLONG d = now.QuadPart - s->qpc0;
            return int64_t(d / freq.QuadPart * kRate + d % freq.QuadPart * kRate / freq.QuadPart);
        };
        // 100-ns-Zeitpunkt des Geräts -> Position auf der Zeitachse. Unbrauchbare Angaben (Treiber): "gerade eben"
        auto posOf = [&](UINT64 qpc, size_t frames, const TimedTrack& t) {
            const int64_t live = posNow() - int64_t(frames);
            if (qpc) {
                const double zero = double(s->qpc0) * 1e7 / double(freq.QuadPart);
                const int64_t p = int64_t((double(qpc) - zero) * kRate / 1e7);
                if (std::abs(p - live) < kRate * 2) return p;
            }
            return !t.empty() && std::abs(t.end() - live) < delay ? t.end() : live;
        };
        int64_t written = 0;
        while (!s->stop && !s->broken) {
            const MicTuning t = s->tuning();
            if (haveSys) sys.readTimed([&](const std::vector<float>& in, UINT64 qpc) {
                sysT.push(in.data(), in.size() / 2, posOf(qpc, in.size() / 2, sysT));
            });
            if (haveMic) mic.readTimed([&](const std::vector<float>& in, UINT64 qpc) {
                const size_t lag = chain.latency();
                const int64_t at = posOf(qpc, in.size() / 2, micT) - int64_t(lag);
                micOut.clear();
                chain.process(in, micOut, t);
                micT.push(micOut.data(), micOut.size() / 2, at);
            });
            int64_t due = posNow() - delay - written;
            while (due > 0 && !s->stop) {
                const size_t n = size_t(std::min<int64_t>(due, kRate));  // nach Hängern höchstens 1 s am Stück
                out.assign(n * 2, 0.f);
                sysT.mix(out.data(), n, written, std::clamp(t.systemVolume, 0, 200) / 100.f);
                micT.mix(out.data(), n, written, 1.f);
                for (float& v : out) v = std::clamp(v, -1.f, 1.f);
                {
                    std::lock_guard<std::mutex> l(s->qm);
                    s->queued += out.size();
                    s->queue.push_back(std::move(out));
                    // ffmpeg liest seit 30 s nichts: die Aufnahme hängt, der Wächter startet sie gleich neu
                    if (s->queued > size_t(kRate) * 2 * 30) s->broken = true;
                }
                s->qcv.notify_one();
                out = {};
                written += int64_t(n);
                due -= int64_t(n);
            }
            Sleep(5);
        }
        sys.close();
        mic.close();
        release(en);
        CoUninitialize();
    });
    return wall0;
}

void SystemAudioPipe::stop() {
    if (!d->thread.joinable() && !d->writer.joinable() && d->pipe == INVALID_HANDLE_VALUE) return;
    {
        std::lock_guard<std::mutex> l(d->qm);
        d->stop = true;
    }
    d->qcv.notify_all();
    // Falls der Thread noch auf ffmpeg wartet: selbst verbinden, damit ConnectNamedPipe zurückkehrt
    HANDLE h = CreateFileW(reinterpret_cast<const wchar_t*>(d->name.utf16()), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    if (d->pipe != INVALID_HANDLE_VALUE) {
        CancelIoEx(d->pipe, nullptr);
        DisconnectNamedPipe(d->pipe);
    }
    if (d->thread.joinable()) d->thread.join();
    if (d->writer.joinable()) d->writer.join();
    if (d->pipe != INVALID_HANDLE_VALUE) CloseHandle(d->pipe);
    d->pipe = INVALID_HANDLE_VALUE;
}

// ---------------------------------------------------------------- Mikrofon-Pegel (Einstellungen)
struct MicLevelMeter::Impl {
    std::thread thread;
    std::atomic<bool> stop{false}, denoise{true};
    std::atomic<float> level{-90.f};
};

MicLevelMeter::MicLevelMeter() : d(new Impl) {}
MicLevelMeter::~MicLevelMeter() { stop(); }

void MicLevelMeter::setDenoise(bool on) { d->denoise = on; }

bool MicLevelMeter::start(const QString& micName) {
    stop();
    if (micName.isEmpty()) return false;
    d->stop = false;
    d->level = -90.f;
    Impl* s = d.get();
    d->thread = std::thread([s, micName] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        IMMDeviceEnumerator* en = nullptr;
        Capture mic;
        bool ok = false;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                       reinterpret_cast<void**>(&en)))) {
            IMMDevice* dev = findCaptureDevice(en, micName);
            if (dev) ok = mic.open(dev, false);
            release(dev);
        }
        // Gleiche Kette wie bei der Aufnahme (ohne Sperre), damit die Anzeige zeigt, was wirklich ankommt
        MicChain chain;
        MicTuning t;
        t.gateDb = -80;
        std::vector<float> in, out;
        while (ok && !s->stop) {
            in.clear();
            out.clear();
            mic.read(in);
            t.denoise = s->denoise;
            chain.process(in, out, t);
            if (!out.empty()) {
                // schnell hoch, langsam runter - wie eine Pegelanzeige im Mischpult
                const float db = chain.levelDb, cur = s->level;
                s->level = db > cur ? db : cur + (db - cur) * 0.25f;
            }
            Sleep(40);
        }
        mic.close();
        release(en);
        CoUninitialize();
    });
    return true;
}

void MicLevelMeter::stop() {
    d->stop = true;
    if (d->thread.joinable()) d->thread.join();
}

float MicLevelMeter::levelDb() const { return d->level; }
bool micMeterSupported() { return true; }

// Mikrofon testen: N Sekunden über WASAPI aufnehmen, durch dieselbe Kette wie im Clip (Klick-Filter, Sperre,
// Lautstärke) schicken und als 16-Bit-WAV speichern
bool recordMicTest(const QString& micName, double seconds, const MicTuning& tuning, const QString& wavOut, QString* error) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IMMDeviceEnumerator* en = nullptr;
    Capture mic;
    bool ok = false;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                   reinterpret_cast<void**>(&en)))) {
        IMMDevice* dev = findCaptureDevice(en, micName);
        if (dev) ok = mic.open(dev, false);
        release(dev);
    }
    std::vector<float> all;
    if (ok) {
        MicChain chain;
        std::vector<float> in, out;
        const size_t want = size_t(seconds * kRate) * 2;
        const DWORD t0 = GetTickCount();
        while (all.size() < want && GetTickCount() - t0 < DWORD(seconds * 1000 + 3000)) {
            in.clear();
            out.clear();
            mic.read(in);
            chain.process(in, out, tuning);
            all.insert(all.end(), out.begin(), out.end());
            Sleep(20);
        }
    }
    mic.close();
    release(en);
    CoUninitialize();
    if (!ok || all.empty()) {
        if (error) *error = L("The microphone could not be opened.");
        return false;
    }
    const uint32_t n = uint32_t(all.size());
    QFile f(wavOut);
    if (!f.open(QIODevice::WriteOnly)) return false;
    auto u32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
    auto u16 = [&](uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
    f.write("RIFF");
    u32(36 + n * 2);
    f.write("WAVEfmt ");
    u32(16); u16(1); u16(2); u32(kRate); u32(kRate * 4); u16(4); u16(16);
    f.write("data");
    u32(n * 2);
    std::vector<int16_t> pcm(n);
    for (uint32_t i = 0; i < n; ++i) pcm[i] = int16_t(std::clamp(all[i], -1.0f, 1.0f) * 32767.0f);
    f.write(reinterpret_cast<const char*>(pcm.data()), qint64(n) * 2);
    return true;
}

void playWavFile(const QString& path) {
    PlaySoundW(reinterpret_cast<LPCWSTR>(path.utf16()), nullptr, SND_FILENAME | SND_ASYNC | SND_NODEFAULT);
}

bool processMicFile(const QString& inRaw, const QString& outRaw, const MicTuning& tuning) {
    QFile in(inRaw), out(outRaw);
    if (!in.open(QIODevice::ReadOnly) || !out.open(QIODevice::WriteOnly)) return false;
    const QByteArray data = in.readAll();
    std::vector<float> src(size_t(data.size()) / sizeof(float)), dst;
    memcpy(src.data(), data.constData(), src.size() * sizeof(float));
    MicChain chain;
    chain.process(src, dst, tuning);
    out.write(reinterpret_cast<const char*>(dst.data()), qint64(dst.size() * sizeof(float)));
    return true;
}

int userIdleSeconds() {
    LASTINPUTINFO li = {sizeof(li), 0};
    return GetLastInputInfo(&li) ? int((GetTickCount() - li.dwTime) / 1000) : -1;
}
