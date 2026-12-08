// MP3 decoders start one at a time (src/GstMp3Startup.h says why).
//
// To see the original crash, run the stress test without the guard; on an
// Apple Silicon Mac it ends in SIGBUS (pc 0x1) almost every run:
//   FKS_TEST_UNGUARDED=1 tst_mp3startup manyDecodersStartingTogetherDoNotCrash

#include "GstMp3Startup.h"
#include "TestMedia.h"

#include <QElapsedTimer>
#include <QFile>
#include <QPair>
#include <QTemporaryDir>
#include <QtTest>

#include <atomic>
#include <barrier>
#include <mutex>
#include <thread>
#include <vector>

#include <gst/gst.h>

namespace {

QByteArray gstPath(const QString& path)
{
#ifdef Q_OS_WIN
    return path.toUtf8();  // GLib file names are UTF-8 on Windows
#else
    return QFile::encodeName(path);
#endif
}

bool unguarded()
{
    return qEnvironmentVariableIntValue("FKS_TEST_UNGUARDED") == 1;
}

// Waits for the pipeline to finish changing state; false (with the reason) on
// error or timeout.
bool settle(GstElement* pipeline, QString* why)
{
    GstState state;
    const GstStateChangeReturn r = gst_element_get_state(pipeline, &state, nullptr, 10 * GST_SECOND);
    if (r == GST_STATE_CHANGE_SUCCESS || r == GST_STATE_CHANGE_NO_PREROLL)
        return true;
    *why = QStringLiteral("state change %1").arg(int(r));
    GstBus* bus = gst_element_get_bus(pipeline);
    if (GstMessage* m = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR)) {
        GError* error = nullptr;
        gst_message_parse_error(m, &error, nullptr);
        *why += QStringLiteral(": ") + QString::fromUtf8(error ? error->message : "?");
        g_clear_error(&error);
        gst_message_unref(m);
    }
    gst_object_unref(bus);
    return false;
}

// Builds the pipeline, prerolls it (which starts its decoder) and tears it down.
bool preroll(const QByteArray& description, QString* why)
{
    GError* error = nullptr;
    GstElement* pipeline = gst_parse_launch(description.constData(), &error);
    if (!pipeline) {
        *why = QString::fromUtf8(error ? error->message : "parse failed");
        g_clear_error(&error);
        return false;
    }
    gst_element_set_state(pipeline, GST_STATE_PAUSED);
    const bool ok = settle(pipeline, why);
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(pipeline);
    return ok;
}

// What a decoder delivered: every buffer's timestamp, length and samples, the
// segments it was told about, and the position the pipeline reported after
// prerolling (after the seek, when there is one). The lyrics clock is that
// position, so equal records mean equal lyrics timing.
struct Decoded {
    struct Buffer {
        GstClockTime pts = GST_CLOCK_TIME_NONE;
        GstClockTime duration = GST_CLOCK_TIME_NONE;
        QByteArray samples;
        bool operator==(const Buffer&) const = default;
    };
    QList<Buffer> buffers;
    QList<QPair<quint64, quint64>> segments;  // start, time
    qint64 positionNs = -1;
    std::mutex lock;  // the streaming thread writes, the test thread reads after EOS
};

void onHandoff(GstElement*, GstBuffer* buffer, GstPad*, gpointer data)
{
    auto* decoded = static_cast<Decoded*>(data);
    Decoded::Buffer b;
    b.pts = GST_BUFFER_PTS(buffer);
    b.duration = GST_BUFFER_DURATION(buffer);
    GstMapInfo map;
    if (gst_buffer_map(buffer, &map, GST_MAP_READ)) {
        b.samples = QByteArray(reinterpret_cast<const char*>(map.data), qsizetype(map.size));
        gst_buffer_unmap(buffer, &map);
    }
    std::lock_guard<std::mutex> lock(decoded->lock);
    decoded->buffers.append(b);
}

GstPadProbeReturn onEvent(GstPad*, GstPadProbeInfo* info, gpointer data)
{
    GstEvent* event = GST_PAD_PROBE_INFO_EVENT(info);
    if (GST_EVENT_TYPE(event) == GST_EVENT_SEGMENT) {
        const GstSegment* segment = nullptr;
        gst_event_parse_segment(event, &segment);
        auto* decoded = static_cast<Decoded*>(data);
        std::lock_guard<std::mutex> lock(decoded->lock);
        decoded->segments.append({segment->start, segment->time});
    }
    return GST_PAD_PROBE_OK;
}

// Decodes the whole song (from fromMs, by an accurate seek, when above 0)
// into a fakesink named "out", recording what arrives.
bool decode(const QByteArray& description, qint64 fromMs, Decoded* decoded, QString* why)
{
    GError* error = nullptr;
    GstElement* pipeline = gst_parse_launch(description.constData(), &error);
    if (!pipeline) {
        *why = QString::fromUtf8(error ? error->message : "parse failed");
        g_clear_error(&error);
        return false;
    }
    GstElement* sink = gst_bin_get_by_name(GST_BIN(pipeline), "out");
    g_object_set(sink, "signal-handoffs", TRUE, "sync", FALSE, nullptr);
    g_signal_connect(sink, "handoff", G_CALLBACK(onHandoff), decoded);
    GstPad* sinkPad = gst_element_get_static_pad(sink, "sink");
    gst_pad_add_probe(sinkPad, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, onEvent, decoded, nullptr);
    gst_object_unref(sinkPad);
    gst_object_unref(sink);
    gst_element_set_state(pipeline, GST_STATE_PAUSED);
    bool ok = settle(pipeline, why);
    if (ok && fromMs > 0) {
        ok = gst_element_seek_simple(pipeline, GST_FORMAT_TIME,
                                     GstSeekFlags(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE),
                                     fromMs * GST_MSECOND)
             && settle(pipeline, why);
        if (!ok && why->isEmpty())
            *why = QStringLiteral("seek refused");
    }
    if (ok) {
        gint64 position = -1;
        if (gst_element_query_position(pipeline, GST_FORMAT_TIME, &position))
            decoded->positionNs = position;
        gst_element_set_state(pipeline, GST_STATE_PLAYING);
        GstBus* bus = gst_element_get_bus(pipeline);
        GstMessage* m = gst_bus_timed_pop_filtered(
            bus, 30 * GST_SECOND, GstMessageType(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
        ok = m && GST_MESSAGE_TYPE(m) == GST_MESSAGE_EOS;
        if (!ok)
            *why = QStringLiteral("no end of stream");
        if (m)
            gst_message_unref(m);
        gst_object_unref(bus);
    }
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(pipeline);
    return ok;
}

void collectFactory(GstBin*, GstBin*, GstElement* element, gpointer data)
{
    if (GstElementFactory* factory = gst_element_get_factory(element))
        static_cast<QStringList*>(data)->append(
            QString::fromUtf8(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory))));
}

} // namespace

class TestMp3Startup : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void theGuardOutranksTheMp3Decoders();
    void everyWayTheProgramDecodesMp3UsesTheGuard();
    void decodedAudioIsIdenticalToMpg123();
    void manyDecodersStartingTogetherDoNotCrash();

private:
    QByteArray uri() const;
    QTemporaryDir m_dir;
    QString m_mp3;
};

void TestMp3Startup::initTestCase()
{
    gst_init(nullptr, nullptr);
    QVERIFY(m_dir.isValid());
    m_mp3 = m_dir.filePath(QStringLiteral("tone.mp3"));
    QVERIFY(testmedia::writeMp3(m_mp3, 3000));
    if (unguarded()) {
        qWarning("FKS_TEST_UNGUARDED=1: the guard is NOT installed");
        return;
    }
    QString detail;
    QVERIFY2(gstmp3::serialiseDecoderStartup(&detail), qPrintable(detail));
    QString again;
    QVERIFY(gstmp3::serialiseDecoderStartup(&again));  // a second call changes nothing
    QCOMPARE(again, detail);
}

QByteArray TestMp3Startup::uri() const
{
    gchar* u = gst_filename_to_uri(gstPath(m_mp3).constData(), nullptr);
    const QByteArray result(u);
    g_free(u);
    return result;
}

void TestMp3Startup::theGuardOutranksTheMp3Decoders()
{
    if (unguarded())
        QSKIP("unguarded run");
    // Ranked as decodebin ranks them, for the parsed MP3 that mpegaudioparse gives.
    GList* decoders = gst_element_factory_list_get_elements(GST_ELEMENT_FACTORY_TYPE_DECODER,
                                                            GST_RANK_MARGINAL);
    GstCaps* caps = gst_caps_from_string(
        "audio/mpeg, mpegversion=(int)1, layer=(int)3, parsed=(boolean)true, rate=(int)44100, channels=(int)2");
    GList* mp3 = gst_element_factory_list_filter(decoders, caps, GST_PAD_SINK, FALSE);
    mp3 = g_list_sort(mp3, gst_plugin_feature_rank_compare_func);
    QStringList names;
    for (GList* l = mp3; l; l = l->next)
        names << QString::fromUtf8(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(l->data)));
    gst_plugin_feature_list_free(mp3);
    gst_plugin_feature_list_free(decoders);
    gst_caps_unref(caps);
    qInfo() << "MP3 decoders by rank:" << names;
    QVERIFY(!names.isEmpty());
    QCOMPARE(names.first(), QString::fromLatin1(gstmp3::kSerialisedDecoder));
    QVERIFY(names.contains(QStringLiteral("mpg123audiodec")));
    // It took mpg123audiodec's place, directly above it, and nothing else's.
    QCOMPARE(names.indexOf(QStringLiteral("mpg123audiodec")), 1);
}

void TestMp3Startup::everyWayTheProgramDecodesMp3UsesTheGuard()
{
    if (unguarded())
        QSKIP("unguarded run");
    // The player and Song Maker previews use playbin; key detection, Smart
    // Autoplay End and Song Maker conversions use uridecodebin; decodebin is
    // what both build on.
    const QByteArray file = gstPath(m_mp3);
    const QList<QByteArray> pipelines = {
        "playbin name=p uri=\"" + uri() + "\" flags=0x2 audio-sink=fakesink video-sink=fakesink",
        "uridecodebin uri=\"" + uri() + "\" ! audioconvert ! fakesink",
        "filesrc location=\"" + file + "\" ! decodebin ! audioconvert ! fakesink",
    };
    for (const QByteArray& description : pipelines) {
        GError* error = nullptr;
        GstElement* pipeline = gst_parse_launch(description.constData(), &error);
        QVERIFY2(pipeline, error ? error->message : "parse failed");
        QStringList used;
        g_signal_connect(pipeline, "deep-element-added", G_CALLBACK(collectFactory), &used);
        const quint64 before = gstmp3::startupStats().starts;
        gst_element_set_state(pipeline, GST_STATE_PAUSED);
        QString why;
        const bool ok = settle(pipeline, &why);
        gst_element_set_state(pipeline, GST_STATE_NULL);
        gst_object_unref(pipeline);
        QVERIFY2(ok, qPrintable(why));
        QVERIFY2(used.contains(QLatin1String(gstmp3::kSerialisedDecoder)), qPrintable(used.join(u' ')));
        QVERIFY2(!used.contains(QStringLiteral("mpg123audiodec")), qPrintable(used.join(u' ')));
        QCOMPARE(gstmp3::startupStats().starts, before + 1);
    }
}

void TestMp3Startup::decodedAudioIsIdenticalToMpg123()
{
    if (unguarded())
        QSKIP("unguarded run");
    // The same buffers (timestamps, lengths and samples), the same segments
    // and the same reported position, from the start and after a seek: the
    // lyrics clock (the audio position) and kMp3LyricsOffsetMs are unaffected.
    const QByteArray file = gstPath(m_mp3);
    const QByteArray plain = "filesrc location=\"" + file + "\" ! mpegaudioparse ! mpg123audiodec ! fakesink name=out";
    const QByteArray guarded = "filesrc location=\"" + file + "\" ! mpegaudioparse ! "
                               + QByteArray(gstmp3::kSerialisedDecoder) + " ! fakesink name=out";
    const QByteArray autoplugged = "filesrc location=\"" + file + "\" ! decodebin ! fakesink name=out";
    for (const qint64 fromMs : {qint64(0), qint64(1234)}) {
        Decoded a, b, c;
        QString why;
        QVERIFY2(decode(plain, fromMs, &a, &why), qPrintable(why));
        QVERIFY2(decode(guarded, fromMs, &b, &why), qPrintable(why));
        QVERIFY2(decode(autoplugged, fromMs, &c, &why), qPrintable(why));
        qsizetype bytes = 0;
        for (const Decoded::Buffer& buffer : std::as_const(a.buffers))
            bytes += buffer.samples.size();
        qInfo() << "from" << fromMs << "ms:" << a.buffers.size() << "buffers," << bytes << "bytes; first at"
                << (a.buffers.isEmpty() ? -1 : qint64(a.buffers.first().pts)) << "ns; position"
                << a.positionNs << "ns";
        QVERIFY(bytes > 100000);
        QCOMPARE(a.positionNs, fromMs * qint64(GST_MSECOND));
        QVERIFY(GST_CLOCK_TIME_IS_VALID(a.buffers.first().pts));
        if (fromMs > 0) {
            // The first sound delivered is the sound at the seek point.
            const Decoded::Buffer& first = a.buffers.first();
            QVERIFY(first.pts <= GstClockTime(fromMs * GST_MSECOND));
            QVERIFY(first.pts + first.duration > GstClockTime(fromMs * GST_MSECOND));
        }
        for (Decoded* other : {&b, &c}) {
            QCOMPARE(other->positionNs, a.positionNs);
            QCOMPARE(other->segments, a.segments);
            QCOMPARE(other->buffers.size(), a.buffers.size());
            QVERIFY(other->buffers == a.buffers);
        }
    }
}

void TestMp3Startup::manyDecodersStartingTogetherDoNotCrash()
{
    // Several threads build and preroll an MP3 pipeline at the same moment,
    // again and again. Without the guard, on Apple Silicon, this crashes.
    constexpr int kThreads = 8;
    constexpr int kRounds = 600;
    const QByteArray description = "filesrc location=\"" + gstPath(m_mp3) + "\" ! decodebin ! fakesink";
    const gstmp3::StartupStats before = gstmp3::startupStats();
    std::barrier together(kThreads);
    std::atomic<int> failures{0};
    QString firstFailure;
    std::mutex failureLock;
    QElapsedTimer timer;
    timer.start();
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&] {
            for (int round = 0; round < kRounds; ++round) {
                together.arrive_and_wait();
                QString why;
                if (!preroll(description, &why)) {
                    std::lock_guard<std::mutex> lock(failureLock);
                    if (failures++ == 0)
                        firstFailure = why;
                }
            }
        });
    }
    for (std::thread& thread : threads)
        thread.join();
    const gstmp3::StartupStats after = gstmp3::startupStats();
    qInfo() << kThreads * kRounds << "pipelines in" << timer.elapsed() << "ms; guarded starts"
            << (after.starts - before.starts) << "; most at once" << after.mostAtOnce;
    QVERIFY2(failures.load() == 0, qPrintable(firstFailure));
    if (unguarded())
        return;
    QCOMPARE(after.starts - before.starts, quint64(kThreads * kRounds));
    QCOMPARE(after.mostAtOnce, 1);
}

QTEST_GUILESS_MAIN(TestMp3Startup)
#include "tst_mp3startup.moc"
