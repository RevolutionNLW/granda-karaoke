#include "maker/PreviewAudio.h"

#include <QUrl>

#include <gst/gst.h>

#include <algorithm>

namespace maker {

namespace {

constexpr guint kPlayFlagAudio = 1 << 1;
constexpr guint kPlayFlagSoftVolume = 1 << 4;
constexpr int kTickMs = 25;
constexpr qint64 kSeekPatienceMs = 1500;

} // namespace

PreviewAudio::PreviewAudio(QObject* parent, QString audioSinkName)
    : QObject(parent)
    , m_sinkName(std::move(audioSinkName))
{
    m_timer.setInterval(kTickMs);
    connect(&m_timer, &QTimer::timeout, this, &PreviewAudio::tick);
}

PreviewAudio::~PreviewAudio()
{
    unload();
}

bool PreviewAudio::load(const QString& path, qint64 offsetMs, qint64 atMs)
{
    unload();
    GstElement* pipeline = gst_element_factory_make("playbin", nullptr);
    if (!pipeline) {
        emit problem(QStringLiteral("the music cannot be played here (no playbin)"));
        return false;
    }
    gst_object_ref_sink(pipeline);
    g_object_set(pipeline, "flags", kPlayFlagAudio | kPlayFlagSoftVolume, nullptr);
    if (!m_sinkName.isEmpty()) {
        if (GstElement* sink = gst_element_factory_make(m_sinkName.toUtf8().constData(), nullptr)) {
            if (g_object_class_find_property(G_OBJECT_GET_CLASS(sink), "sync"))
                g_object_set(sink, "sync", TRUE, nullptr);
            g_object_set(pipeline, "audio-sink", sink, nullptr);
        }
    }
    const QByteArray uri = QUrl::fromLocalFile(path).toEncoded();
    g_object_set(pipeline, "uri", uri.constData(), nullptr);
    if (gst_element_set_state(pipeline, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE) {
        gst_element_set_state(pipeline, GST_STATE_NULL);
        gst_object_unref(pipeline);
        emit problem(QStringLiteral("the music could not be opened"));
        return false;
    }
    m_pipeline = pipeline;
    m_path = path;
    m_offsetMs = offsetMs;
    m_ready = false;
    m_playing = false;
    m_durationMs = 0;
    m_atEnd = false;
    m_positionMs = std::max<qint64>(0, atMs);
    m_pendingSeek = m_positionMs;
    m_timer.start();
    emit positionChanged(m_positionMs);
    return true;
}

void PreviewAudio::unload()
{
    m_timer.stop();
    if (m_pipeline) {
        gst_element_set_state(m_pipeline, GST_STATE_NULL);
        gst_object_unref(m_pipeline);
        m_pipeline = nullptr;
    }
    m_path.clear();
    m_ready = false;
    m_pendingSeek = m_seekHoldMs = -1;
    // Nothing loaded: nothing of the last recording's place or length is kept.
    m_positionMs = m_durationMs = m_offsetMs = 0;
    m_atEnd = false;
    if (m_playing) {
        m_playing = false;
        emit playingChanged(false);
    }
}

void PreviewAudio::play()
{
    if (!m_pipeline || m_playing)
        return;
    if (looping() && (m_positionMs < m_loopFrom || m_positionMs >= m_loopTo))
        seek(m_loopFrom);
    else if (m_atEnd)
        seek(0);  // at the end: from the start
    gst_element_set_state(m_pipeline, GST_STATE_PLAYING);
    m_playing = true;
    emit playingChanged(true);
}

void PreviewAudio::pause()
{
    if (!m_pipeline || !m_playing)
        return;
    gst_element_set_state(m_pipeline, GST_STATE_PAUSED);
    m_playing = false;
    emit playingChanged(false);
}

void PreviewAudio::toggle()
{
    m_playing ? pause() : play();
}

void PreviewAudio::seek(qint64 songMs)
{
    // Not limited to the length: an MP3's is only an estimate until it has
    // been read (a seek past the end just ends it).
    songMs = std::max<qint64>(0, songMs);
    m_atEnd = false;
    m_positionMs = songMs;
    if (!m_pipeline || !m_ready || !seekFile(songMs))
        m_pendingSeek = songMs;
    emit positionChanged(m_positionMs);
}

bool PreviewAudio::seekFile(qint64 songMs)
{
    const qint64 fileMs = std::max<qint64>(0, songMs + m_offsetMs);
    const bool ok = gst_element_seek_simple(m_pipeline, GST_FORMAT_TIME,
                                            GstSeekFlags(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE),
                                            fileMs * GST_MSECOND);
    if (ok) {
        m_seekHoldMs = songMs;
        m_seekClock.start();
    }
    return ok;
}

qint64 PreviewAudio::positionNow() const
{
    if (m_pipeline && m_playing && (!m_ready || m_seekHoldMs >= 0 || m_pendingSeek >= 0))
        return -1;
    if (!m_pipeline || !m_ready || !m_playing)
        return m_positionMs;
    gint64 position = 0;
    if (!gst_element_query_position(m_pipeline, GST_FORMAT_TIME, &position) || position < 0)
        return m_positionMs;
    const qint64 songMs = std::max<qint64>(0, position / GST_MSECOND - m_offsetMs);
    return m_durationMs > 0 ? std::min(songMs, m_durationMs) : songMs;
}

void PreviewAudio::setLoop(qint64 fromMs, qint64 toMs)
{
    if (toMs - fromMs < 200) {
        clearLoop();
        return;
    }
    m_loopFrom = std::max<qint64>(0, fromMs);
    m_loopTo = toMs;
    if (m_positionMs < m_loopFrom || m_positionMs >= m_loopTo)
        seek(m_loopFrom);
}

void PreviewAudio::clearLoop()
{
    m_loopFrom = m_loopTo = 0;
}

void PreviewAudio::tick()
{
    if (!m_pipeline)
        return;
    GstBus* bus = gst_element_get_bus(m_pipeline);
    while (GstMessage* message = gst_bus_pop(bus)) {
        switch (GST_MESSAGE_TYPE(message)) {
        case GST_MESSAGE_ASYNC_DONE:
            m_ready = true;
            if (m_pendingSeek >= 0) {
                const qint64 target = m_pendingSeek;
                m_pendingSeek = -1;
                seekFile(target);
            } else {
                m_seekHoldMs = -1;  // a seek has arrived
            }
            break;
        case GST_MESSAGE_EOS:
            // Round the loop again only if it starts before the end (and the
            // audio can go there); otherwise the loop is over and so is the song.
            if (looping() && (m_durationMs <= 0 || m_loopFrom < m_durationMs) && seekFile(m_loopFrom)) {
                m_positionMs = m_loopFrom;
                emit positionChanged(m_positionMs);
            } else {
                clearLoop();
                gst_element_set_state(m_pipeline, GST_STATE_PAUSED);
                m_atEnd = true;
                if (m_durationMs > 0)
                    m_positionMs = m_durationMs;
                if (m_playing) {
                    m_playing = false;
                    emit playingChanged(false);
                }
                emit positionChanged(m_positionMs);
            }
            break;
        case GST_MESSAGE_ERROR: {
            GError* error = nullptr;
            gst_message_parse_error(message, &error, nullptr);
            const QString text = error ? QString::fromUtf8(error->message) : QStringLiteral("unknown");
            if (error)
                g_error_free(error);
            emit problem(QStringLiteral("the music stopped playing (%1)").arg(text));
            gst_message_unref(message);
            gst_object_unref(bus);
            unload();
            return;
        }
        default:
            break;
        }
        gst_message_unref(message);
    }
    gst_object_unref(bus);
    if (m_ready) {
        // Known once the file has been looked into, and more exactly as it
        // is read (an MP3 without a Xing header).
        gint64 duration = 0;
        if (gst_element_query_duration(m_pipeline, GST_FORMAT_TIME, &duration) && duration > 0)
            m_durationMs = std::max<qint64>(1, duration / GST_MSECOND - m_offsetMs);
    }
    if (m_seekHoldMs >= 0 && m_seekClock.elapsed() > kSeekPatienceMs)
        m_seekHoldMs = -1;
    if (!m_ready || m_seekHoldMs >= 0 || m_pendingSeek >= 0)
        return;  // the position shown is the one asked for until the audio is there
    gint64 position = 0;
    if (!gst_element_query_position(m_pipeline, GST_FORMAT_TIME, &position) || position < 0)
        return;
    qint64 songMs = std::max<qint64>(0, position / GST_MSECOND - m_offsetMs);
    if (m_durationMs > 0)
        songMs = std::min(songMs, m_durationMs);
    if (m_playing && looping() && songMs >= m_loopTo) {
        seek(m_loopFrom);
        return;
    }
    if (songMs != m_positionMs) {
        m_positionMs = songMs;
        emit positionChanged(m_positionMs);
    }
}

} // namespace maker
