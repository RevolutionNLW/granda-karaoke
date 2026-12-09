#include "GstMp3Startup.h"

#include <QLoggingCategory>

#include <atomic>
#include <mutex>

#include <gst/gst.h>
// Only the class layout is used (stable across GStreamer 1.x); no gstaudio
// function is called, so nothing extra is linked.
#include <gst/audio/gstaudiodecoder.h>

Q_LOGGING_CATEGORY(lcMp3Startup, "fks.audio.mp3")

namespace gstmp3 {
namespace {

constexpr char kParentDecoder[] = "mpg123audiodec";
constexpr char kTypeName[] = "FksSerialisedMpg123AudioDec";

std::mutex g_startLock;                                    // held only inside start()
gboolean (*g_parentStart)(GstAudioDecoder*) = nullptr;     // set once, in classInit
std::atomic<quint64> g_starts{0};
std::atomic<int> g_inside{0};
std::atomic<int> g_mostAtOnce{0};

gboolean serialisedStart(GstAudioDecoder* decoder)
{
    std::lock_guard<std::mutex> lock(g_startLock);
    const int inside = ++g_inside;
    int most = g_mostAtOnce.load();
    while (inside > most && !g_mostAtOnce.compare_exchange_weak(most, inside)) {
    }
    const gboolean ok = g_parentStart(decoder);
    --g_inside;
    ++g_starts;
    return ok;
}

void classInit(gpointer klass, gpointer)
{
    // install() has checked, before registering anything, that the parent has
    // a start() and kept it in g_parentStart; the parent's class is the same.
    static_cast<GstAudioDecoderClass*>(klass)->start = serialisedStart;
    // Pad templates and the rest of the metadata ("Codec/Decoder/Audio") are
    // inherited, so decodebin offers it for exactly the same MP3 caps.
    gst_element_class_add_metadata(GST_ELEMENT_CLASS(klass), GST_ELEMENT_METADATA_LONGNAME,
                                   "mpg123 mp3 decoder (one start at a time)");
}

bool install(QString* why)
{
    if (!gst_is_initialized()) {
        *why = QStringLiteral("GStreamer is not started");
        return false;
    }
    GstElementFactory* factory = gst_element_factory_find(kParentDecoder);
    if (!factory) {
        *why = QStringLiteral("no %1").arg(QLatin1String(kParentDecoder));
        return false;
    }
    const guint parentRank = gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(factory));
    GstPluginFeature* loaded = gst_plugin_feature_load(GST_PLUGIN_FEATURE(factory));
    gst_object_unref(factory);
    if (!loaded) {
        *why = QStringLiteral("%1 could not be loaded").arg(QLatin1String(kParentDecoder));
        return false;
    }
    const GType parentType = gst_element_factory_get_element_type(GST_ELEMENT_FACTORY(loaded));
    gst_object_unref(loaded);

    const GType audioDecoderType = g_type_from_name("GstAudioDecoder");
    if (parentType == 0 || audioDecoderType == 0 || !g_type_is_a(parentType, audioDecoderType)) {
        *why = QStringLiteral("%1 is not a GstAudioDecoder").arg(QLatin1String(kParentDecoder));
        return false;
    }
#if GLIB_CHECK_VERSION(2, 70, 0)
    if (G_TYPE_IS_FINAL(parentType)) {
        *why = QStringLiteral("%1 cannot be subclassed").arg(QLatin1String(kParentDecoder));
        return false;
    }
#endif
    if (parentRank == G_MAXUINT) {
        *why = QStringLiteral("%1 is already at the highest rank").arg(QLatin1String(kParentDecoder));
        return false;
    }
    // Checked before anything is registered: a failure leaves GStreamer exactly
    // as it was, so MP3s would still decode with plain mpg123audiodec.
    auto* parentClass = static_cast<GstAudioDecoderClass*>(g_type_class_ref(parentType));
    g_parentStart = parentClass->start;
    g_type_class_unref(parentClass);  // the plugin's type stays registered for the program's life
    if (!g_parentStart) {
        *why = QStringLiteral("%1 has no start step to serialise").arg(QLatin1String(kParentDecoder));
        return false;
    }
    GTypeQuery query;
    g_type_query(parentType, &query);
    if (query.type == 0 || query.class_size > G_MAXUINT16 || query.instance_size > G_MAXUINT16) {
        *why = QStringLiteral("%1's type could not be read").arg(QLatin1String(kParentDecoder));
        return false;
    }
    GTypeInfo info{};
    info.class_size = static_cast<guint16>(query.class_size);
    info.class_init = classInit;
    info.instance_size = static_cast<guint16>(query.instance_size);
    const GType type = g_type_register_static(parentType, kTypeName, &info, GTypeFlags(0));
    if (type == 0) {
        *why = QStringLiteral("the serialised decoder type could not be registered");
        return false;
    }
    // A static element (no plugin file), ranked just above mpg123audiodec so
    // it takes mpg123audiodec's place and nothing else's.
    if (!gst_element_register(nullptr, kSerialisedDecoder, parentRank + 1, type)) {
        *why = QStringLiteral("the serialised decoder could not be registered");
        return false;
    }
    // Keep the class for the life of the program (class_init has run).
    g_type_class_ref(type);
    *why = QStringLiteral("%1 at rank %2, above %3 at rank %4")
               .arg(QLatin1String(kSerialisedDecoder)).arg(parentRank + 1)
               .arg(QLatin1String(kParentDecoder)).arg(parentRank);
    return true;
}

} // namespace

bool serialiseDecoderStartup(QString* detail)
{
    static std::once_flag once;
    static bool installed = false;
    static QString reason;
    std::call_once(once, [] {
        installed = install(&reason);
        if (installed)
            qCInfo(lcMp3Startup).noquote() << "MP3 decoder start-up serialised:" << reason;
        else
            qCCritical(lcMp3Startup).noquote() << "MP3 decoder start-up NOT serialised:" << reason;
    });
    if (detail)
        *detail = reason;
    return installed;
}

bool guardRequired()
{
#if defined(__aarch64__) || defined(__arm__) || defined(_M_ARM64) || defined(_M_ARM)
    return true;
#else
    return false;
#endif
}

StartupStats startupStats()
{
    return {g_starts.load(), g_mostAtOnce.load()};
}

} // namespace gstmp3
