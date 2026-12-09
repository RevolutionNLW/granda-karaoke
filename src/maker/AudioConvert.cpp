#include "maker/AudioConvert.h"

#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QUrl>

#include <gst/gst.h>

namespace maker {

namespace {

QString describe(GstMessage* message)
{
    GError* error = nullptr;
    gchar* debug = nullptr;
    gst_message_parse_error(message, &error, &debug);
    const QString text = QString::fromUtf8(error ? error->message : "unknown error");
    g_clear_error(&error);
    g_free(debug);
    return text;
}

QByteArray fileLocation(const QString& path)
{
#ifdef Q_OS_WIN
    return path.toUtf8();  // GLib file names are UTF-8 on Windows
#else
    return QFile::encodeName(path);
#endif
}

// Runs `description` (with elements "source" and, optionally, "sink") to the
// end. Returns false with *error, or false with an empty *error if stopped.
bool runPipeline(const QByteArray& description, const QString& input, const QString& output, QString* error,
                 const ConvertControl& control, qint64* durationMs = nullptr)
{
    const auto fail = [error](const QString& why) {
        if (error)
            *error = why;
        return false;
    };
    if (error)
        error->clear();
    if (!gst_is_initialized())
        return fail(QStringLiteral("the audio system is not ready"));
    {
        QFile file(input);
        if (!file.open(QIODevice::ReadOnly) || file.read(1).isEmpty())
            return fail(QStringLiteral("the music file cannot be read"));
    }
    GError* parseError = nullptr;
    GstElement* pipeline = gst_parse_launch(description.constData(), &parseError);
    if (!pipeline || parseError) {
        const QString why = QString::fromUtf8(parseError ? parseError->message : "?");
        g_clear_error(&parseError);
        if (pipeline)
            gst_object_unref(gst_object_ref_sink(pipeline));
        return fail(QStringLiteral("the audio components are missing (%1)").arg(why));
    }
    gst_object_ref_sink(pipeline);
    GstElement* source = gst_bin_get_by_name(GST_BIN(pipeline), "source");
    const QByteArray uri = QUrl::fromLocalFile(QFileInfo(input).absoluteFilePath()).toEncoded();
    g_object_set(source, "uri", uri.constData(), nullptr);
    gst_object_unref(source);
    if (GstElement* sink = gst_bin_get_by_name(GST_BIN(pipeline), "sink")) {
        const QByteArray location = fileLocation(output);
        g_object_set(sink, "location", location.constData(), nullptr);
        gst_object_unref(sink);
    }

    bool ok = false;
    bool stopped = false;
    QString why;
    GstBus* bus = gst_element_get_bus(pipeline);
    gst_element_set_state(pipeline, GST_STATE_PLAYING);
    QElapsedTimer sinceProgress;
    sinceProgress.start();
    for (;;) {
        if (control.stop && control.stop()) {
            stopped = true;
            break;
        }
        GstMessage* message = gst_bus_timed_pop_filtered(
            bus, 100 * GST_MSECOND, GstMessageType(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
        if (control.progress && sinceProgress.elapsed() >= 200) {
            sinceProgress.restart();
            gint64 position = 0;
            gint64 duration = 0;
            if (gst_element_query_position(pipeline, GST_FORMAT_TIME, &position)
                && gst_element_query_duration(pipeline, GST_FORMAT_TIME, &duration) && duration > 0)
                control.progress(qBound(0.0, double(position) / double(duration), 1.0));
        }
        if (!message)
            continue;
        if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS) {
            ok = true;
            if (durationMs) {
                gint64 position = 0;
                if (gst_element_query_position(pipeline, GST_FORMAT_TIME, &position))
                    *durationMs = position / GST_MSECOND;
            }
        } else {
            why = describe(message);
        }
        gst_message_unref(message);
        break;
    }
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipeline);
    if (stopped)
        return false;
    if (!ok)
        return fail(QStringLiteral("the music could not be read (%1)").arg(why));
    if (control.progress)
        control.progress(1.0);
    return true;
}

} // namespace

bool convertAudio(const QString& input, const QString& output, AudioTarget target, QString* error,
                  const ConvertControl& control)
{
    QString caps;
    QString encoder;
    switch (target) {
    case AudioTarget::Wav44kStereo:
        caps = QStringLiteral("audio/x-raw,format=S16LE,rate=44100,channels=2");
        encoder = QStringLiteral("wavenc");
        break;
    case AudioTarget::Wav16kMono:
        caps = QStringLiteral("audio/x-raw,format=S16LE,rate=16000,channels=1");
        encoder = QStringLiteral("wavenc");
        break;
    case AudioTarget::Mp3:
        caps = QStringLiteral("audio/x-raw,rate=44100,channels=2");
        // A Xing header: players know the exact length and can seek
        // exactly (VBR frames differ in size).
        encoder = QStringLiteral("lamemp3enc target=quality quality=2 ! xingmux");
        break;
    case AudioTarget::Mp3Best:
        caps = QStringLiteral("audio/x-raw,rate=44100,channels=2");
        encoder = QStringLiteral("lamemp3enc target=quality quality=0 ! xingmux");
        break;
    }
    const QString partial = output + QStringLiteral(".partial");
    QFile::remove(partial);
    const QByteArray description = QStringLiteral(
        "uridecodebin name=source ! audioconvert ! audioresample ! %1 ! %2 ! filesink name=sink")
        .arg(caps, encoder).toUtf8();
    if (!runPipeline(description, input, partial, error, control)) {
        QFile::remove(partial);
        return false;
    }
    QFile::remove(output);
    if (!QFile::rename(partial, output)) {
        QFile::remove(partial);
        if (error)
            *error = QStringLiteral("the converted audio could not be saved");
        return false;
    }
    return true;
}

QList<AudioComponent> requiredAudioComponents()
{
    return {
        {"uridecodebin", "reading music"},
        {"decodebin", "reading music"},
        {"typefind", "recognising the music format"},
        {"audioconvert", "converting audio"},
        {"audioresample", "converting audio"},
        {"capsfilter", "converting audio"},
        {"filesink", "writing audio"},
        {"fakesink", "measuring the song's length"},
        {"wavenc", "writing WAV for separating and listening"},
        {"lamemp3enc", "writing the MP3"},
        {"xingmux", "writing the MP3's length and seek table"},
        {"flacparse", "reading FLAC"},
        {"flacdec", "reading FLAC"},
        {"id3demux", "reading MP3 (and ID3 tags in other files)"},
        {"apedemux", "reading APE tags"},
        {"mpegaudioparse", "reading MP3"},
        {"mpg123audiodec", "reading MP3"},
        {"wavparse", "reading WAV"},
        {"aiffparse", "reading AIFF"},
        {"oggdemux", "reading OGG and Opus"},
        {"vorbisdec", "reading OGG Vorbis"},
        {"opusparse", "reading Opus"},
        {"opusdec", "reading Opus"},
#ifdef Q_OS_MACOS
        {"qtdemux", "reading M4A"},
        {"aacparse", "reading M4A (AAC)"},
        {"atdec", "reading M4A (AAC, macOS decoder)"},
#endif
    };
}

QStringList requiredAudioPlugins()
{
    return {QStringLiteral("typefindfunctions")};
}

QStringList missingAudioComponents()
{
    QStringList missing;
    if (!gst_is_initialized())
        return {QStringLiteral("the audio system (not started)")};
    for (const AudioComponent& c : requiredAudioComponents()) {
        GstElementFactory* factory = gst_element_factory_find(c.element);
        if (!factory)
            missing << QStringLiteral("%1 (%2)").arg(QLatin1String(c.element), QLatin1String(c.purpose));
        else
            gst_object_unref(factory);
    }
    for (const QString& name : requiredAudioPlugins()) {
        GstPlugin* plugin = gst_registry_find_plugin(gst_registry_get(), name.toUtf8().constData());
        if (!plugin)
            missing << QStringLiteral("%1 (recognising music formats)").arg(name);
        else
            gst_object_unref(plugin);
    }
    return missing;
}

QString offeredMusicFormats()
{
#ifdef Q_OS_MACOS
    return QStringLiteral("Music (*.flac *.mp3 *.wav *.aiff *.aif *.ogg *.opus *.m4a)");
#else
    return QStringLiteral("Music (*.flac *.mp3 *.wav *.aiff *.aif *.ogg *.opus)");
#endif
}

qint64 audioDurationMs(const QString& path, QString* error)
{
    qint64 duration = -1;
    const QByteArray description = QByteArrayLiteral(
        "uridecodebin name=source ! audioconvert ! fakesink sync=false enable-last-sample=false");
    if (!runPipeline(description, path, QString(), error, {}, &duration))
        return -1;
    return duration;
}

} // namespace maker
