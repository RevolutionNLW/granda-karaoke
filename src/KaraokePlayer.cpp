#include "KaraokePlayer.h"

#include "AppStorage.h"
#include "AudioOutputs.h"
#include "GstMp3Startup.h"
#include "Logging.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSysInfo>
#include <QUrl>

#include <gst/gst.h>

#include <cstdlib>

#include <algorithm>
#include <cmath>

namespace {

constexpr int kTickIntervalMs = 20;
constexpr int kStateWaitSeconds = 5;
constexpr qint64 kTempoRetryWindowMs = 1000;
constexpr qint64 kTempoSeekWatchdogMs = 2000;

constexpr qint64 kMaxCdgBytes = 64 * 1024 * 1024;

// playbin "flags": audio only (no video/visualisation for MP3 cover art),
// with software volume so a volume control can be added later.
constexpr guint kPlayFlagAudio = 1 << 1;
constexpr guint kPlayFlagSoftVolume = 1 << 4;

const char* stateName(GstState state)
{
    return gst_element_state_get_name(state);
}

} // namespace

KaraokePlayer::KaraokePlayer(QObject* parent, const QString& audioSinkName)
    : QObject(parent)
    , m_audioSinkName(audioSinkName)
{
    m_timer.setInterval(kTickIntervalMs);
    m_timer.setTimerType(Qt::PreciseTimer);
    connect(&m_timer, &QTimer::timeout, this, &KaraokePlayer::tick);
}

KaraokePlayer::~KaraokePlayer()
{
    reportSkippedTotal();
    destroyPipeline();
}

namespace {

// A file path for GStreamer in an environment variable. GLib reads the
// Windows environment as UTF-16, so any user or folder name survives there.
void setEnvironmentPath(const char* name, const QString& path)
{
#ifdef Q_OS_WIN
    const QString wideName = QString::fromLatin1(name);
    const QString widePath = QDir::toNativeSeparators(path);
    _wputenv_s(reinterpret_cast<const wchar_t*>(wideName.utf16()),
               reinterpret_cast<const wchar_t*>(widePath.utf16()));
#else
    qputenv(name, QFile::encodeName(path));
#endif
}

} // namespace

QList<const char*> KaraokePlayer::requiredElements()
{
    return {"playbin", "decodebin", "uridecodebin", "typefind", "filesrc",
            "id3demux", "mpegaudioparse", "mpg123audiodec",
            "audioconvert", "audioresample", "capsfilter", "volume",
            "scaletempo", "pitch", "autoaudiosink", "audiotestsrc", "fakesink"};
}

QString KaraokePlayer::missingAudioComponentsMessage()
{
    return QStringLiteral("Frankie's Karaoke Studio could not start because the karaoke audio "
                          "components are missing.\n\nPlease reinstall the program.");
}

bool KaraokePlayer::initializeGStreamer(QString* errorMessage, const QString& registryFile)
{
    // Use a registry private to this application so a different GStreamer
    // installation on the same machine cannot interfere with plugin discovery.
    if (!registryFile.isEmpty()) {
        setEnvironmentPath("GST_REGISTRY", registryFile);
    } else if (!qEnvironmentVariableIsSet("GST_REGISTRY")) {
        const QString dir = appstorage::folder();
        if (!dir.isEmpty() && QDir().mkpath(dir)) {
            const QString registry = QDir(dir).filePath(
                QStringLiteral("gstreamer-registry-%1.bin").arg(QSysInfo::buildCpuArchitecture()));
            setEnvironmentPath("GST_REGISTRY", registry);
        }
    }

    for (const char* name : {"GST_REGISTRY_1_0", "GST_PLUGIN_PATH", "GST_PLUGIN_PATH_1_0",
                             "GST_PLUGIN_SYSTEM_PATH", "GST_PLUGIN_SYSTEM_PATH_1_0",
                             "GST_PLUGIN_SCANNER", "GST_PLUGIN_SCANNER_1_0"}) {
        if (qEnvironmentVariableIsSet(name)) {
            qCInfo(lcPlayer) << "Ignoring external plugin path" << name << "=" << qgetenv(name);
            qunsetenv(name);
        }
    }

    // A packaged copy carries its own audio components beside the program
    // (lib/gstreamer-1.0). They are the only ones used, whatever else is
    // installed on the computer, and its own plugin scanner checks them.
    const QDir programFolder(QCoreApplication::applicationDirPath());
    const QString bundledPlugins = programFolder.filePath(QStringLiteral("lib/gstreamer-1.0"));
    if (QFileInfo(bundledPlugins).isDir()) {
        // Only the program's own plugin list, whatever the computer has set.
        const QString registry = !registryFile.isEmpty() ? registryFile
            : QDir(appstorage::folder()).filePath(
                  QStringLiteral("gstreamer-registry-%1.bin").arg(QSysInfo::buildCpuArchitecture()));
        qunsetenv("GST_REGISTRY");
        setEnvironmentPath("GST_REGISTRY_1_0", registry);
        setEnvironmentPath("GST_PLUGIN_SYSTEM_PATH_1_0", bundledPlugins);
        for (const QString& scannerName : {QStringLiteral("gst-plugin-scanner.exe"),
                                           QStringLiteral("gst-plugin-scanner")}) {
            const QString scanner = programFolder.filePath(scannerName);
            if (QFileInfo(scanner).isFile()) {
                setEnvironmentPath("GST_PLUGIN_SCANNER_1_0", scanner);
                break;
            }
        }
        qCInfo(lcPlayer).noquote() << "Using the packaged audio components in" << bundledPlugins;
    }

    GError* error = nullptr;
    if (!gst_init_check(nullptr, nullptr, &error)) {
        qCCritical(lcPlayer) << "gst_init_check failed:" << (error ? error->message : "unknown error");
        g_clear_error(&error);
        if (errorMessage)
            *errorMessage = missingAudioComponentsMessage();
        return false;
    }

    gchar* version = gst_version_string();
    qCInfo(lcPlayer) << "Initialised" << version << "registry:"
                     << (qEnvironmentVariableIsSet("GST_REGISTRY_1_0") ? qgetenv("GST_REGISTRY_1_0")
                                                                       : qgetenv("GST_REGISTRY"));
    g_free(version);

    if (GstPlugin* plugin = gst_plugin_load_by_name("coreelements")) {
        qCInfo(lcPlayer) << "Loaded coreelements:" << gst_plugin_get_filename(plugin);
        gst_object_unref(plugin);
    }
    // Every piece a karaoke song needs: none may be missing, or songs would
    // load and then play silently or not at all. The names go to the log only.
    QStringList missing;
    for (const char* name : requiredElements()) {
        GstElementFactory* factory = gst_element_factory_find(name);
        if (!factory) {
            missing.append(QLatin1String(name));
            continue;
        }
        GstPlugin* plugin = gst_plugin_feature_get_plugin(GST_PLUGIN_FEATURE(factory));
        qCInfo(lcPlayer).noquote() << "Audio component" << name << "from"
                                   << (plugin && gst_plugin_get_filename(plugin)
                                           ? QString::fromUtf8(gst_plugin_get_filename(plugin))
                                           : QStringLiteral("(built in)"));
        if (plugin)
            gst_object_unref(plugin);
        gst_object_unref(factory);
    }
    if (!missing.isEmpty()) {
        qCCritical(lcPlayer).noquote() << "Required GStreamer elements missing:" << missing.join(QStringLiteral(", "));
        if (errorMessage)
            *errorMessage = missingAudioComponentsMessage();
        return false;
    }
    // Before any pipeline exists: MP3 decoders then start one at a time
    // (GstMp3Startup.h says why). Where the guard is needed (ARM) and cannot
    // be installed, the program stops here, as for a missing component,
    // rather than crash later at random; elsewhere the log says so.
    if (!gstmp3::serialiseDecoderStartup() && gstmp3::guardRequired()) {
        if (errorMessage)
            *errorMessage = missingAudioComponentsMessage();
        return false;
    }
    return true;
}

bool KaraokePlayer::ensurePipeline()
{
    if (m_pipeline)
        return true;

    m_pipeline = gst_element_factory_make("playbin", "karaoke-playbin");
    if (!m_pipeline) {
        qCCritical(lcPlayer) << "Could not create playbin";
        return false;
    }
    gst_object_ref_sink(m_pipeline);
    g_object_set(m_pipeline, "flags", kPlayFlagAudio | kPlayFlagSoftVolume, nullptr);

    if (!installAudioFilter()) {
        destroyPipeline();
        return false;
    }

    if (!m_audioSinkName.isEmpty()) {
        GstElement* sink = gst_element_factory_make(m_audioSinkName.toUtf8().constData(), nullptr);
        if (!sink) {
            qCCritical(lcPlayer) << "Could not create audio sink" << m_audioSinkName;
            destroyPipeline();
            return false;
        }
        if (g_object_class_find_property(G_OBJECT_GET_CLASS(sink), "sync"))
            g_object_set(sink, "sync", TRUE, nullptr);
        g_object_set(m_pipeline, "audio-sink", sink, nullptr);
    } else if (!m_outputName.isEmpty()) {
        // A chosen output; if it is not connected the default is used, and
        // the chosen one is looked for again at the next song.
        if (GstElement* sink = audio::createSink(m_outputName))
            g_object_set(m_pipeline, "audio-sink", sink, nullptr);
        else
            m_outputChanged = true;
    }
    g_object_set(m_pipeline, "volume", m_volumePercent / 100.0, nullptr);
    return true;
}

bool KaraokePlayer::installAudioFilter()
{
    GstElement* filter = gst_bin_new("karaoke-audio-filter");
    GstElement* convertIn = gst_element_factory_make("audioconvert", nullptr);
    GstElement* resampleIn = gst_element_factory_make("audioresample", nullptr);
    GstElement* capsFilter = gst_element_factory_make("capsfilter", nullptr);
    GstElement* scaleTempo = gst_element_factory_make("scaletempo", nullptr);
    GstElement* pitch = gst_element_factory_make("pitch", "karaoke-pitch");
    GstElement* convertOut = gst_element_factory_make("audioconvert", nullptr);
    GstElement* resampleOut = gst_element_factory_make("audioresample", nullptr);
    if (!filter || !convertIn || !resampleIn || !capsFilter || !scaleTempo || !pitch
        || !convertOut || !resampleOut) {
        qCCritical(lcPlayer) << "Could not create the key/tempo audio filter";
        for (GstElement* element : {convertIn, resampleIn, capsFilter, scaleTempo,
                                    pitch, convertOut, resampleOut}) {
            if (element)
                gst_object_unref(element);
        }
        if (filter)
            gst_object_unref(filter);
        return false;
    }

    GstCaps* caps = gst_caps_new_simple("audio/x-raw",
        "format", G_TYPE_STRING, "F32LE",
        "layout", G_TYPE_STRING, "interleaved", nullptr);
    g_object_set(capsFilter, "caps", caps, nullptr);
    gst_caps_unref(caps);
    g_object_set(pitch, "pitch", 1.0, "tempo", 1.0, "rate", 1.0, nullptr);

    gst_bin_add_many(GST_BIN(filter), convertIn, resampleIn, capsFilter, scaleTempo,
                     pitch, convertOut, resampleOut, nullptr);
    if (!gst_element_link_many(convertIn, resampleIn, capsFilter, scaleTempo, pitch,
                               convertOut, resampleOut, nullptr)) {
        qCCritical(lcPlayer) << "Could not link the key/tempo audio filter";
        gst_object_unref(filter);
        return false;
    }

    GstPad* sinkPad = gst_element_get_static_pad(convertIn, "sink");
    GstPad* srcPad = gst_element_get_static_pad(resampleOut, "src");
    GstPad* sinkGhost = sinkPad ? gst_ghost_pad_new("sink", sinkPad) : nullptr;
    GstPad* srcGhost = srcPad ? gst_ghost_pad_new("src", srcPad) : nullptr;
    if (sinkPad)
        gst_object_unref(sinkPad);
    if (srcPad)
        gst_object_unref(srcPad);
    if (!sinkGhost || !srcGhost
        || !gst_element_add_pad(filter, sinkGhost)
        || !gst_element_add_pad(filter, srcGhost)) {
        qCCritical(lcPlayer) << "Could not expose the key/tempo audio filter pads";
        if (sinkGhost && !GST_OBJECT_PARENT(sinkGhost))
            gst_object_unref(sinkGhost);
        if (srcGhost && !GST_OBJECT_PARENT(srcGhost))
            gst_object_unref(srcGhost);
        gst_object_unref(filter);
        return false;
    }

    gst_object_ref_sink(filter);
    g_object_set(m_pipeline, "audio-filter", filter, nullptr);
    gst_object_unref(filter);
    m_pitchElement = pitch;
    applyKey();
    return true;
}

void KaraokePlayer::destroyPipeline()
{
    m_timer.stop();
    if (!m_pipeline)
        return;
    gst_element_set_state(m_pipeline, GST_STATE_NULL);
    gst_object_unref(m_pipeline);
    m_pipeline = nullptr;
    m_pitchElement = nullptr;
    resetActiveTempo();
}

bool KaraokePlayer::setPipelineState(int gstState)
{
    const auto target = static_cast<GstState>(gstState);
    const GstStateChangeReturn ret = gst_element_set_state(m_pipeline, target);
    if (ret != GST_STATE_CHANGE_FAILURE)
        return true;

    qCWarning(lcPlayer) << "State change to" << stateName(target) << "failed";
    // The bus normally carries the specific error; report that if present.
    tick();
    if (!m_errorReported)
        fail(QStringLiteral("The song \"%1\" could not be played.").arg(m_song.displayName()));
    return false;
}

bool KaraokePlayer::load(const SongPair& pair)
{
    qCInfo(lcPlayer) << "Loading" << pair.mp3Path << "+" << pair.cdgPath;

    auto loadFailed = [this](const QString& message) {
        m_lastError = message;
        emit errorOccurred(message);
        return false;
    };

    const bool replacingSong = hasSong();
    QFile cdgFile(pair.cdgPath);
    if (!cdgFile.open(QIODevice::ReadOnly)) {
        qCWarning(lcCdg) << "Cannot open" << pair.cdgPath << ":" << cdgFile.errorString();
        return loadFailed(QStringLiteral("The lyrics file for \"%1\" could not be opened.")
                              .arg(pair.displayName()));
    }
    auto tooLarge = [&]() {
        return loadFailed(QStringLiteral("The lyrics file for \"%1\" is too large (maximum 64 MB).")
                              .arg(pair.displayName()));
    };
    if (cdgFile.size() > kMaxCdgBytes)
        return tooLarge();
    // Bound the read too, in case the file grows after the size check.
    const QByteArray bytes = cdgFile.read(kMaxCdgBytes + 1);
    if (bytes.size() > kMaxCdgBytes)
        return tooLarge();
    cdg::CdgDecoder candidate;
    candidate.setData(std::vector<std::uint8_t>(bytes.begin(), bytes.end()));
    if (cdgFile.error() != QFileDevice::NoError || candidate.graphicsPacketCount() == 0) {
        qCWarning(lcCdg) << "CDG file unreadable or without graphics:" << bytes.size() << "bytes";
        return loadFailed(QStringLiteral("The lyrics file for \"%1\" is empty or damaged.")
                              .arg(pair.displayName()));
    }
    // Validation succeeded; only now release the old song and its pipeline state.
    m_errorReported = false;
    m_lastError.clear();
    reportSkippedTotal();
    if (m_pipeline) {
        gst_element_set_state(m_pipeline, GST_STATE_NULL);
        discardPendingMessages();
    }
    m_timer.stop();
    m_song = {};
    if (m_modernLyrics) {
        m_modernLyrics.reset();
        emit modernLyricsChanged(nullptr);
    }
    m_positionMs = 0;
    m_durationMs = 0;
    m_skippedWarningLogged = false;
    m_decoder = std::move(candidate);
    // A replacement decoder can have the same revision as the previous one.
    m_shownRevision = m_decoder.revision() - 1;
    setState(State::Empty);
    emitFrameIfChanged();
    if (m_decoder.trailingBytes() != 0)
        qCWarning(lcCdg) << "CDG file has" << m_decoder.trailingBytes()
                         << "trailing bytes (incomplete packet); ignoring them";
    qCInfo(lcCdg) << "CDG packets:" << m_decoder.packetCount()
                  << "duration ms:" << m_decoder.durationMs();

    // A newly chosen sound output starts with this song.
    if (m_outputChanged) {
        destroyPipeline();
        m_outputChanged = false;
    }
    if (!ensurePipeline())
        return loadFailed(QStringLiteral("The audio system could not play music."));

    if (replacingSong) {
        m_keySemitones = 0;
        m_tempoPercent = 100;
        emit settingsChanged(m_keySemitones, m_tempoPercent);
    }
    applyKey();
    resetActiveTempo();

    const QByteArray uri = QUrl::fromLocalFile(pair.mp3Path).toEncoded();
    g_object_set(m_pipeline, "uri", uri.constData(), nullptr);

    m_song = pair;
    // Modern lyrics beside the MP3: used only when valid and made for this
    // very audio; otherwise the CD+G, exactly as before.
    {
        lyrics::ModernLyrics modern;
        QString why;
        if (lyrics::loadFor(pair.mp3Path, &modern, &why)) {
            m_modernLyrics = std::make_shared<const lyrics::ModernLyrics>(std::move(modern));
            qCInfo(lcPlayer).noquote() << "Modern lyrics:" << m_modernLyrics->lines.size() << "lines,"
                                       << m_modernLyrics->countIns.size() << "count-ins";
            emit modernLyricsChanged(m_modernLyrics);
        } else if (!why.isEmpty()) {
            qCWarning(lcPlayer).noquote() << "Modern lyrics not used (CD+G shown):" << why;
        }
    }
    // Pre-roll so a damaged MP3 is reported now rather than when Play is pressed.
    // Errors arrive asynchronously on the bus and are handled by tick().
    if (gst_element_set_state(m_pipeline, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE) {
        qCWarning(lcPlayer) << "Pre-roll failed for" << uri;
        tick();
        if (!m_errorReported)
            fail(QStringLiteral("The music file for \"%1\" could not be played.").arg(pair.displayName()));
        m_timer.start();
        return true;  // The song is loaded but in the Error state; the user has been told.
    }

    m_decoder.reset();
    emitFrameIfChanged();
    setState(State::Ready);
    m_timer.start();
    return true;
}

void KaraokePlayer::setAudioOutput(const QString& name)
{
    if (name == m_outputName)
        return;
    qCInfo(lcPlayer).noquote() << "Sound output:" << (name.isEmpty() ? QStringLiteral("default") : name);
    m_outputName = name;
    // Nothing loaded: the next pipeline is made with the new output anyway.
    if (m_pipeline && !hasSong())
        destroyPipeline();
    else
        m_outputChanged = m_pipeline != nullptr;
}

void KaraokePlayer::setVolumePercent(int percent)
{
    m_volumePercent = qBound(0, percent, 100);
    if (m_pipeline)
        g_object_set(m_pipeline, "volume", m_volumePercent / 100.0, nullptr);
}

void KaraokePlayer::play()
{
    if (!hasSong() || !m_pipeline || m_state == State::Playing)
        return;

    if (m_state == State::Ready) {
        // Pre-roll errors belong to this attempt, not a previous playback.
        tick();
        if (m_state == State::Error)
            return;
    }
    const bool resuming = m_state == State::Paused;
    m_errorReported = false;
    m_lastError.clear();
    if (!resuming) {
        if (m_state == State::Stopped || m_state == State::Finished || m_state == State::Error)
            discardPendingMessages();
        // Every other state is already positioned at the beginning.
        m_positionMs = 0;
        m_decoder.reset();
        emitFrameIfChanged();
        if (!prepareForStart())
            return;
    }
    qCInfo(lcPlayer) << (resuming ? "Resuming at" : "Playing from") << m_positionMs << "ms";
    if (!setPipelineState(GST_STATE_PLAYING))
        return;
    setState(State::Playing);
}

void KaraokePlayer::setKeySemitones(int semitones)
{
    const int value = std::clamp(semitones, kMinKey, kMaxKey);
    if (m_keySemitones == value)
        return;
    m_keySemitones = value;
    applyKey();
    emit settingsChanged(m_keySemitones, m_tempoPercent);
}

void KaraokePlayer::setTempoPercent(int percent)
{
    const int value = std::clamp(percent, kMinTempo, kMaxTempo);
    if (m_tempoPercent == value)
        return;
    m_tempoPercent = value;
    emit settingsChanged(m_keySemitones, m_tempoPercent);
    if (m_state == State::Playing || m_state == State::Paused) {
        m_tempoRetryTimer.invalidate();
        m_tempoRetryWarningLogged = false;
        requestLiveTempoSeek();
    }
}

void KaraokePlayer::applyKey()
{
    if (!m_pitchElement)
        return;
    const double ratio = std::pow(2.0, static_cast<double>(m_keySemitones) / 12.0);
    g_object_set(m_pitchElement, "pitch", ratio, nullptr);
}

void KaraokePlayer::resetActiveTempo()
{
    m_appliedTempoPercent = 100;
    m_seekingTempoPercent = 100;
    m_tempoSeekInFlight = false;
    m_tempoRetryPending = false;
    m_tempoRetryWarningLogged = false;
    m_tempoRetryTimer.invalidate();
    m_tempoSeekTimer.invalidate();
    m_lastGoodPositionMs = 0;
    m_hasLastGoodPosition = false;
}

bool KaraokePlayer::prepareForStart()
{
    applyKey();
    const GstStateChangeReturn stateResult = gst_element_set_state(m_pipeline, GST_STATE_PAUSED);
    if (stateResult == GST_STATE_CHANGE_FAILURE) {
        tick();
        if (!m_errorReported)
            fail(QStringLiteral("The song \"%1\" could not be played.").arg(m_song.displayName()));
        return false;
    }

    GstState current = GST_STATE_NULL;
    const GstStateChangeReturn waitResult = gst_element_get_state(
        m_pipeline, &current, nullptr, kStateWaitSeconds * GST_SECOND);
    tick();
    if (m_errorReported)
        return false;
    if (waitResult == GST_STATE_CHANGE_FAILURE || current != GST_STATE_PAUSED) {
        qCWarning(lcPlayer) << "Timed out waiting for audio pre-roll";
        fail(QStringLiteral("The song \"%1\" could not be played.").arg(m_song.displayName()));
        return false;
    }

    resetActiveTempo();
    if (m_tempoPercent != 100 && !beginTempoSeek(0, true)) {
        if (!m_errorReported)
            fail(QStringLiteral("The song \"%1\" could not be played.").arg(m_song.displayName()));
        return false;
    }
    return true;
}

bool KaraokePlayer::beginTempoSeek(qint64 positionMs, bool waitForCompletion)
{
    const int requestedTempo = m_tempoPercent;
    if (!performTempoSeek(positionMs, requestedTempo)) {
        if (waitForCompletion) {
            const double rate = static_cast<double>(requestedTempo) / 100.0;
            qCWarning(lcPlayer) << "Tempo seek was rejected at" << positionMs << "ms; rate" << rate;
        }
        return false;
    }
    m_seekingTempoPercent = requestedTempo;
    m_tempoSeekInFlight = true;
    m_tempoRetryPending = false;
    m_tempoSeekTimer.start();
    return !waitForCompletion || waitForTempoSeek();
}

bool KaraokePlayer::performTempoSeek(qint64 positionMs, int tempoPercent)
{
    const double rate = static_cast<double>(tempoPercent) / 100.0;
    return gst_element_seek(m_pipeline, rate, GST_FORMAT_TIME,
        static_cast<GstSeekFlags>(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE),
        GST_SEEK_TYPE_SET, positionMs * GST_MSECOND,
        GST_SEEK_TYPE_NONE, GST_CLOCK_TIME_NONE);
}

bool KaraokePlayer::acceptTempoSeekCompletion()
{
    return true;
}

bool KaraokePlayer::waitForTempoSeek()
{
    // A flushing seek while PAUSED re-prerolls. Waiting on the state (rather
    // than popping the bus) leaves every message for tick() to handle normally.
    const GstStateChangeReturn result = gst_element_get_state(
        m_pipeline, nullptr, nullptr, kStateWaitSeconds * GST_SECOND);
    tick();
    if (m_errorReported)
        return false;
    if (result != GST_STATE_CHANGE_SUCCESS) {
        qCWarning(lcPlayer) << "Timed out waiting for the tempo change";
        m_tempoSeekInFlight = false;
        m_tempoSeekTimer.invalidate();
        return false;
    }
    completeTempoSeek();
    return true;
}

void KaraokePlayer::requestLiveTempoSeek()
{
    if (m_tempoSeekInFlight)
        return; // completeTempoSeek() applies the latest requested value.
    if (m_tempoPercent == m_appliedTempoPercent) {
        m_tempoRetryPending = false;
        return;
    }

    qint64 position = 0;
    if (queryAudioPosition(position) && (position > 0 || m_state == State::Paused)) {
        m_lastGoodPositionMs = position;
        m_hasLastGoodPosition = true;
    } else if (m_hasLastGoodPosition && m_lastGoodPositionMs > 0) {
        position = m_lastGoodPositionMs;
    } else {
        m_tempoRetryPending = true;
        return;
    }
    if (beginTempoSeek(position, false)) {
        m_tempoRetryTimer.invalidate();
        m_tempoRetryWarningLogged = false;
        return;
    }

    if (!m_tempoRetryTimer.isValid())
        m_tempoRetryTimer.start();
    if (m_tempoRetryTimer.elapsed() < kTempoRetryWindowMs) {
        m_tempoRetryPending = true;
    } else {
        m_tempoRetryPending = false;
        if (!m_tempoRetryWarningLogged) {
            qCWarning(lcPlayer) << "Tempo change could not be applied after retrying for"
                                << kTempoRetryWindowMs << "ms; it will be used on the next start";
            m_tempoRetryWarningLogged = true;
        }
    }
}

void KaraokePlayer::serviceLiveTempoSeek()
{
    if (m_tempoSeekInFlight && m_tempoSeekTimer.isValid()
        && m_tempoSeekTimer.elapsed() >= kTempoSeekWatchdogMs) {
        qCWarning(lcPlayer) << "Tempo seek did not complete within" << kTempoSeekWatchdogMs
                            << "ms; retrying the latest tempo";
        m_tempoSeekInFlight = false;
        m_tempoSeekTimer.invalidate();
        m_tempoRetryPending = m_tempoPercent != m_appliedTempoPercent;
        m_tempoRetryTimer.invalidate();
        m_tempoRetryWarningLogged = false;
    }
    if (m_tempoRetryPending && !m_tempoSeekInFlight)
        requestLiveTempoSeek();
}

void KaraokePlayer::completeTempoSeek()
{
    if (!m_tempoSeekInFlight)
        return;
    m_tempoSeekInFlight = false;
    m_tempoSeekTimer.invalidate();
    m_appliedTempoPercent = m_seekingTempoPercent;
    if (m_tempoPercent != m_appliedTempoPercent)
        requestLiveTempoSeek();
}

void KaraokePlayer::pause()
{
    if (m_state != State::Playing)
        return;
    if (!setPipelineState(GST_STATE_PAUSED))
        return;
    syncToAudioPosition();
    qCInfo(lcPlayer) << "Paused at" << m_positionMs << "ms";
    setState(State::Paused);
}

void KaraokePlayer::stop()
{
    if (!hasSong() || !m_pipeline)
        return;
    qCInfo(lcPlayer) << "Stopping at" << m_positionMs << "ms";
    // READY releases the decoder and audio device and returns to the start.
    gst_element_set_state(m_pipeline, GST_STATE_READY);
    discardPendingMessages();
    reportSkippedTotal();
    resetToBeginning();
    resetActiveTempo();
    setState(State::Stopped);
}

void KaraokePlayer::finishEarly()
{
    if (!m_pipeline || m_state != State::Playing)
        return;
    qCInfo(lcPlayer) << "Ending the song at" << m_positionMs << "ms of" << m_durationMs
                     << "ms: the rest is silence";
    finishSong(true);
}

void KaraokePlayer::finishSong(bool early)
{
    gst_element_set_state(m_pipeline, GST_STATE_READY);
    // Nothing from the song's last moments (its own end) may follow.
    if (early)
        discardPendingMessages();
    reportSkippedTotal();
    resetToBeginning();
    resetActiveTempo();
    setState(State::Finished);
}

void KaraokePlayer::tick()
{
    if (!m_pipeline)
        return;

    GstBus* bus = gst_element_get_bus(m_pipeline);
    while (GstMessage* message = gst_bus_pop(bus)) {
        handleMessage(message);
        gst_message_unref(message);
    }
    gst_object_unref(bus);

    if (m_state == State::Playing || m_state == State::Paused) {
        syncToAudioPosition();
        serviceLiveTempoSeek();
    }
}

bool KaraokePlayer::queryAudioPosition(qint64& positionMs) const
{
    gint64 position = 0;
    if (!gst_element_query_position(m_pipeline, GST_FORMAT_TIME, &position) || position < 0)
        return false;
    positionMs = position / GST_MSECOND;
    return true;
}

void KaraokePlayer::syncToAudioPosition()
{
    qint64 ms = 0;
    if (!queryAudioPosition(ms) || ms < 0)
        return;  // Still starting; keep the current lyrics.

    m_lastGoodPositionMs = ms;
    m_hasLastGoodPosition = true;

    if (m_durationMs <= 0) {
        gint64 duration = 0;
        if (gst_element_query_duration(m_pipeline, GST_FORMAT_TIME, &duration) && duration > 0)
            m_durationMs = duration / GST_MSECOND;
    }

    if (ms != m_positionMs) {
        m_positionMs = ms;
        emit positionChanged(m_positionMs, m_durationMs);
    }
    m_decoder.advanceTo(m_positionMs);
    if (m_decoder.skippedInstructions() != 0 && !m_skippedWarningLogged) {
        qCWarning(lcCdg) << "Ignoring malformed or unsupported CDG instructions;"
                           " total will be logged when the song ends";
        m_skippedWarningLogged = true;
    }
    // Rewinding replays packets: count each skipped instruction only once.
    m_reportedSkipped = std::max(m_reportedSkipped, m_decoder.skippedInstructions());
    emitFrameIfChanged();
}

void KaraokePlayer::handleError(GstMessage* message, bool report)
{
    GError* error = nullptr;
    gchar* debug = nullptr;
    gst_message_parse_error(message, &error, &debug);
    const QString source = QString::fromUtf8(GST_OBJECT_NAME(GST_MESSAGE_SRC(message)));
    qCCritical(lcPlayer) << "GStreamer error from" << source << ":"
                         << (error ? error->message : "?") << "|" << (debug ? debug : "");

    QString userMessage;
    if (error && error->domain == GST_STREAM_ERROR) {
        userMessage = QStringLiteral("The music file for \"%1\" could not be played. "
                                     "It may be damaged or in an unsupported format.")
                          .arg(m_song.displayName());
    } else if (error && error->domain == GST_RESOURCE_ERROR && source.contains(QLatin1String("sink"))) {
        userMessage = QStringLiteral("The computer's sound output could not be used. "
                                     "Please check that speakers or headphones are connected.");
    } else if (error && error->domain == GST_RESOURCE_ERROR) {
        userMessage = QStringLiteral("The music file for \"%1\" could not be read.")
                          .arg(m_song.displayName());
    } else {
        userMessage = QStringLiteral("The song \"%1\" could not be played.").arg(m_song.displayName());
    }
    g_clear_error(&error);
    g_free(debug);
    if (report)
        fail(userMessage);
}

void KaraokePlayer::discardPendingMessages()
{
    if (!m_pipeline)
        return;
    GstBus* bus = gst_element_get_bus(m_pipeline);
    while (GstMessage* message = gst_bus_pop(bus)) {
        if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR)
            handleError(message, false);  // Preserve diagnostics, never surface stale errors.
        gst_message_unref(message);
    }
    gst_object_unref(bus);
}

void KaraokePlayer::reportSkippedTotal()
{
    if (m_reportedSkipped != 0) {
        qCInfo(lcCdg) << "Total ignored CDG instructions:" << m_reportedSkipped;
        m_reportedSkipped = 0;
    }
}

bool KaraokePlayer::hasAutoAudioFakeSink(GstElement* pipeline)
{
    if (!GST_IS_BIN(pipeline))
        return false;
    GstIterator* iterator = gst_bin_iterate_recurse(GST_BIN(pipeline));
    GValue item = G_VALUE_INIT;
    bool found = false;
    bool done = false;
    while (!done && !found) {
        switch (gst_iterator_next(iterator, &item)) {
        case GST_ITERATOR_OK: {
            auto* element = GST_ELEMENT(g_value_get_object(&item));
            GstElementFactory* factory = gst_element_get_factory(element);
            if (factory && g_str_equal(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)), "fakesink")) {
                GstObject* parent = gst_object_get_parent(GST_OBJECT(element));
                GstElementFactory* parentFactory = parent && GST_IS_ELEMENT(parent)
                    ? gst_element_get_factory(GST_ELEMENT(parent)) : nullptr;
                found = parentFactory && g_str_equal(
                    gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(parentFactory)), "autoaudiosink");
                if (parent)
                    gst_object_unref(parent);
            }
            g_value_reset(&item);
            break;
        }
        case GST_ITERATOR_RESYNC:
            gst_iterator_resync(iterator);
            break;
        default:
            done = true;
            break;
        }
    }
    if (G_VALUE_TYPE(&item))
        g_value_unset(&item);
    gst_iterator_free(iterator);
    return found;
}

void KaraokePlayer::checkAudioSink()
{
    if (!m_audioSinkName.isEmpty())
        return;
    // Bus state messages can describe an older transition. At READY, an
    // autoaudiosink may contain its placeholder fakesink even on a healthy device.
    GstState current;
    if (gst_element_get_state(m_pipeline, &current, nullptr, 0) != GST_STATE_CHANGE_SUCCESS
        || current < GST_STATE_PAUSED)
        return;
    if (hasAutoAudioFakeSink(m_pipeline)) {
        fail(QStringLiteral("The computer's sound output could not be used. "
                            "Please check that speakers or headphones are connected."));
    }
}

void KaraokePlayer::handleMessage(GstMessage* message)
{
    switch (GST_MESSAGE_TYPE(message)) {
    case GST_MESSAGE_ERROR:
        handleError(message, true);
        break;
    case GST_MESSAGE_WARNING: {
        GError* error = nullptr;
        gchar* debug = nullptr;
        gst_message_parse_warning(message, &error, &debug);
        qCWarning(lcPlayer) << "GStreamer warning:" << (error ? error->message : "?") << "|" << (debug ? debug : "");
        g_clear_error(&error);
        g_free(debug);
        break;
    }
    case GST_MESSAGE_EOS:
        if (m_state != State::Playing)
            break;
        qCInfo(lcPlayer) << "End of song at" << m_positionMs << "ms";
        finishSong(false);
        break;
    case GST_MESSAGE_ASYNC_DONE:
        if (GST_MESSAGE_SRC(message) == GST_OBJECT(m_pipeline)
            && m_tempoSeekInFlight && acceptTempoSeekCompletion())
            completeTempoSeek();
        break;
    case GST_MESSAGE_STATE_CHANGED:
        if (GST_MESSAGE_SRC(message) == GST_OBJECT(m_pipeline)) {
            GstState oldState, newState, pending;
            gst_message_parse_state_changed(message, &oldState, &newState, &pending);
            qCDebug(lcPlayer) << "Pipeline" << stateName(oldState) << "->" << stateName(newState);
            if (newState == GST_STATE_PAUSED || newState == GST_STATE_PLAYING)
                checkAudioSink();
        }
        break;
    default:
        break;
    }
}

void KaraokePlayer::resetToBeginning()
{
    m_decoder.reset();
    m_positionMs = 0;
    emit positionChanged(m_positionMs, m_durationMs);
    emitFrameIfChanged();
}

void KaraokePlayer::fail(const QString& userMessage)
{
    if (m_errorReported)
        return;
    m_errorReported = true;
    // A chosen output that failed (e.g. unplugged) is looked for afresh with
    // the next song, rather than reusing the failed one.
    if (!m_outputName.isEmpty())
        m_outputChanged = true;
    if (m_pipeline) {
        gst_element_set_state(m_pipeline, GST_STATE_READY);
        discardPendingMessages();
    }
    resetActiveTempo();
    reportSkippedTotal();
    resetToBeginning();
    m_lastError = userMessage;
    setState(State::Error);
    emit errorOccurred(userMessage);
}

void KaraokePlayer::setState(State state)
{
    if (m_state == state)
        return;
    qCDebug(lcPlayer) << "State" << m_state << "->" << state;
    m_state = state;
    emit stateChanged(state);
}

void KaraokePlayer::emitFrameIfChanged()
{
    if (m_decoder.revision() == m_shownRevision)
        return;
    m_shownRevision = m_decoder.revision();
    emit frameChanged(currentFrame());
}

QImage KaraokePlayer::currentFrame() const
{
    QImage image(cdg::CdgDecoder::kWidth, cdg::CdgDecoder::kHeight, QImage::Format_RGB32);
    m_decoder.renderArgb32(reinterpret_cast<std::uint32_t*>(image.bits()),
                           static_cast<int>(image.bytesPerLine() / 4));
    return image;
}
