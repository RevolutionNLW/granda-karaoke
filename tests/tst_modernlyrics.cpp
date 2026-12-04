// Modern lyrics (.fkslyrics): the format, its checks, what is on screen when,
// and the painting. Invented lyrics only.
#include "lyrics/LyricsPainter.h"
#include "lyrics/ModernLyrics.h"

#include <QCryptographicHash>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QTemporaryDir>
#include <QTest>

using namespace lyrics;

namespace {

Line line(qint64 start, const QStringList& words, qint64 wordMs = 400)
{
    Line l;
    l.startMs = start;
    qint64 t = start;
    for (const QString& w : words) {
        l.words.append(Word{w, t, t + wordMs});
        t += wordMs;
    }
    l.endMs = t;
    return l;
}

ModernLyrics song()
{
    ModernLyrics m;
    m.title = QStringLiteral("Morning Lane");
    m.artist = QStringLiteral("Test Singers");
    m.audioFile = QStringLiteral("Test Singers - Morning Lane.mp3");
    m.durationMs = 60000;
    m.audioSha256 = QByteArray(32, '\x11');
    m.offsetMs = 26;
    m.timing.meter = QStringLiteral("4/4");
    m.timing.anchors = {{0, 2000}, {100, 52000}};
    m.timing.confidence = 0.8;
    m.lines = {line(10000, {QStringLiteral("the"), QStringLiteral("kettle"), QStringLiteral("sings")}),
               line(12000, {QStringLiteral("a"), QStringLiteral("morning"), QStringLiteral("tune")}),
               line(40000, {QStringLiteral("down"), QStringLiteral("the"), QStringLiteral("lane")})};
    m.sections = {{QStringLiteral("instrumental"), 14000, 39000, QStringLiteral("Instrumental")}};
    m.countIns = {{{8000, 8500, 9000, 9500}, 10000}, {{38000, 38500, 39000, 39500}, 40000}};
    return m;
}

int goldPixels(const QImage& image)
{
    int n = 0;
    for (int y = 0; y < image.height(); ++y) {
        const QRgb* row = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            const QColor c(row[x]);
            n += c.red() > 180 && c.green() > 130 && c.green() < 210 && c.blue() < 120;
        }
    }
    return n;
}

QImage render(const ModernLyrics& m, qint64 at, QSize size = {1366, 768}, double dpr = 1.0)
{
    QImage image(size * dpr, QImage::Format_ARGB32_Premultiplied);
    image.setDevicePixelRatio(dpr);
    QPainter p(&image);
    paintLyrics(p, QRectF(QPointF(0, 0), QSizeF(size)), m, at);
    p.end();
    return image;
}

QByteArray mutated(const ModernLyrics& m, const std::function<void(QJsonObject&)>& change)
{
    QJsonObject root = QJsonDocument::fromJson(serialize(m)).object();
    change(root);
    return QJsonDocument(root).toJson();
}

} // namespace

class TestModernLyrics : public QObject {
    Q_OBJECT

private slots:
    void roundTrip();
    void doubtfulFilesAreRefused();
    void sidecarIsFoundBesideTheMp3();
    void mp3AudioIgnoresTags();
    void whatIsOnScreenWhen();
    void countInDotsFollowTheBeats();
    void goldNeverRunsAhead();
    void crispAtEverySize();
    void longWordsStayOnScreen();
};

void TestModernLyrics::roundTrip()
{
    const ModernLyrics m = song();
    ModernLyrics back;
    QString error;
    QVERIFY2(parse(serialize(m), &back, &error), qPrintable(error));
    QCOMPARE(serialize(back), serialize(m));
    QCOMPARE(back.lines.size(), 3);
    QCOMPARE(back.lines[1].words[1].text, QStringLiteral("morning"));
    QCOMPARE(back.countIns[0].beatsMs.size(), 4);
    QCOMPARE(back.timing.anchors[1].ms, qint64(52000));
    QCOMPARE(back.offsetMs, qint64(26));
}

void TestModernLyrics::doubtfulFilesAreRefused()
{
    const ModernLyrics m = song();
    ModernLyrics out;
    QString error;
    const auto refused = [&](const QByteArray& json, const char* what) {
        const bool ok = parse(json, &out, &error);
        if (ok)
            qWarning("accepted: %s", what);
        return !ok;
    };
    QVERIFY(refused("not json", "garbage"));
    QVERIFY(refused(QByteArray(int(kMaxFileBytes) + 10, ' '), "too large"));
    QVERIFY(refused(mutated(m, [](QJsonObject& r) { r[QStringLiteral("format")] = QStringLiteral("other"); }), "format"));
    QVERIFY(refused(mutated(m, [](QJsonObject& r) { r[QStringLiteral("version")] = 2; }), "newer version"));
    QVERIFY(error.contains(QStringLiteral("newer")));
    QVERIFY(refused(mutated(m, [](QJsonObject& r) {
                        QJsonObject a = r[QStringLiteral("audio")].toObject();
                        a[QStringLiteral("audioSha256")] = QStringLiteral("abcd");
                        r[QStringLiteral("audio")] = a;
                    }),
                    "short fingerprint"));
    ModernLyrics bad = song();
    bad.lines[1].startMs = 10500;  // overlaps line 1
    QVERIFY(refused(serialize(bad), "overlap"));
    bad = song();
    bad.lines[0].words[0].startMs = 9000;  // before its line
    QVERIFY(refused(serialize(bad), "word outside its line"));
    bad = song();
    bad.countIns[0].beatsMs = {8000, 10500};  // after the entrance
    QVERIFY(refused(serialize(bad), "dot after entrance"));
    bad = song();
    bad.timing.anchors = {{0, 2000}, {100, 1000}};
    QVERIFY(refused(serialize(bad), "anchors backwards"));
    bad = song();
    bad.lines[2].endMs = bad.durationMs + kEndSlackMs + 1;
    QVERIFY(refused(serialize(bad), "past the end"));
    bad = song();
    for (int i = 0; i < kMaxWordsPerLine + 1; ++i)
        bad.lines[0].words.append(Word{QStringLiteral("x"), 11200, 11200});
    QVERIFY(refused(serialize(bad), "too many words"));
    QVERIFY(refused(mutated(m, [](QJsonObject& r) {
                        QJsonObject a = r[QStringLiteral("audio")].toObject();
                        a[QStringLiteral("durationMs")] = 1.5;
                        r[QStringLiteral("audio")] = a;
                    }),
                    "fractional time"));
    // Numbers far outside any time (converting them would be undefined).
    for (const char* huge : {"1e300", "-1e300", "9.3e18", "-9.3e18"}) {
        QByteArray json = serialize(m);
        json.replace("\"durationMs\":60000", QByteArray("\"durationMs\":") + huge);
        QVERIFY(refused(json, huge));
        json = serialize(m);
        json.replace("\"startMs\":10000", QByteArray("\"startMs\":") + huge);
        QVERIFY(refused(json, huge));
    }
    // Without lines (or with lines of the wrong kind) the CD+G is better.
    QVERIFY(refused(mutated(m, [](QJsonObject& r) { r.remove(QStringLiteral("lines")); }), "no lines"));
    QVERIFY(refused(mutated(m, [](QJsonObject& r) { r[QStringLiteral("lines")] = QJsonObject(); }), "lines not a list"));
    QVERIFY(refused(mutated(m, [](QJsonObject& r) { r[QStringLiteral("lines")] = QJsonArray(); }), "empty lines"));
    QVERIFY(refused(mutated(m, [](QJsonObject& r) { r[QStringLiteral("countIns")] = 3; }), "count-ins not a list"));
    QVERIFY(refused(mutated(m, [](QJsonObject& r) { r[QStringLiteral("audio")] = QStringLiteral("x"); }), "audio"));
}

void TestModernLyrics::sidecarIsFoundBesideTheMp3()
{
    QTemporaryDir dir;
    const QString mp3 = dir.filePath(QStringLiteral("Band - Song.mp3"));
    QFile empty(mp3);
    QVERIFY(empty.open(QIODevice::WriteOnly));
    empty.close();
    QVERIFY(sidecarPathFor(mp3).isEmpty());
    QFile upper(dir.filePath(QStringLiteral("Band - Song.FKSLYRICS")));
    QVERIFY(upper.open(QIODevice::WriteOnly));
    upper.close();
    QCOMPARE(QFileInfo(sidecarPathFor(mp3)).fileName().toLower(), QStringLiteral("band - song.fkslyrics"));
    QString why;
    ModernLyrics out;
    QVERIFY(!loadFor(mp3, &out, &why));  // empty: refused, with a reason for the log
    QVERIFY(!why.isEmpty());
    // The name in another letter case (on disks that tell them apart).
    QVERIFY(QFile::rename(upper.fileName(), dir.filePath(QStringLiteral("BAND - SONG.fkslyrics"))));
    QCOMPARE(QFileInfo(sidecarPathFor(mp3)).fileName().toLower(), QStringLiteral("band - song.fkslyrics"));
    // Never more than the limit is read.
    QFile big(sidecarPathFor(mp3));
    QVERIFY(big.open(QIODevice::WriteOnly));
    QVERIFY(big.write(QByteArray(int(kMaxFileBytes) + 100, ' ')) > kMaxFileBytes);
    big.close();
    QByteArray bytes;
    QVERIFY(!readSidecar(big.fileName(), &bytes, &why));
    QVERIFY(bytes.size() <= kMaxFileBytes + 1);
    QVERIFY(!loadFor(mp3, &out, &why));
    QVERIFY(why.contains(QStringLiteral("too large")));
}

void TestModernLyrics::mp3AudioIgnoresTags()
{
    const QByteArray audio("\xFF\xFB\x90\x64 frames", 12);
    QByteArray tag("ID3\x03\x00\x00\x00\x00\x00\x05", 10);
    tag.append("abcde");
    QCOMPARE(mpegAudioPayload(tag + audio), audio);
    QCOMPARE(mpegAudioPayload(audio), audio);
}

void TestModernLyrics::whatIsOnScreenWhen()
{
    const ModernLyrics m = song();
    QVERIFY(screenAt(m, 1000).titlePage);                 // long introduction
    ScreenState s = screenAt(m, 7000);                     // lead time: the first lines appear
    QVERIFY(!s.titlePage);
    QCOMPARE(s.firstLine, 0);
    s = screenAt(m, 11000);                                // singing line 1
    QCOMPARE(s.firstLine, 0);
    QVERIFY(s.lineCount >= 2);
    s = screenAt(m, 12500);                                // line 2 (12.0-13.2 s)
    QCOMPARE(s.firstLine, 1);
    QVERIFY(screenAt(m, 25000).instrumental);              // the long break
    QCOMPARE(screenAt(m, 39200).firstLine, 2);             // count-in leads back in
    s = screenAt(m, 50000);                                // after the last line
    QCOMPARE(s.firstLine, -1);
    QVERIFY(!s.titlePage && !s.instrumental);
}

void TestModernLyrics::countInDotsFollowTheBeats()
{
    const ModernLyrics m = song();
    QCOMPARE(screenAt(m, 7400).countIn, -1);   // more than a beat before the first dot
    QCOMPARE(screenAt(m, 7600).dotsLeft, 4);
    QCOMPARE(screenAt(m, 7999).dotsLeft, 4);
    QCOMPARE(screenAt(m, 8000).dotsLeft, 3);   // one goes on each beat, not before
    QCOMPARE(screenAt(m, 8500).dotsLeft, 2);
    QCOMPARE(screenAt(m, 9499).dotsLeft, 1);
    QCOMPARE(screenAt(m, 9500).dotsLeft, 0);
    QCOMPARE(screenAt(m, 10000).countIn, -1);  // sung: no dots over the words
}

void TestModernLyrics::goldNeverRunsAhead()
{
    const ModernLyrics m = song();
    const Word& first = m.lines[0].words[0];
    QCOMPARE(wordProgress(first, first.startMs - 1), 0.0);
    QCOMPARE(wordProgress(first, first.startMs), 0.0);
    QCOMPARE(wordProgress(first, first.startMs + 200), 0.5);
    QCOMPARE(wordProgress(first, first.endMs), 1.0);
    // On screen: no gold before the first word is due (dots are gold, so
    // compare just after the last dot), then more and more.
    const int before = goldPixels(render(m, 9999));
    const int half = goldPixels(render(m, 10200));
    const int line = goldPixels(render(m, 11100));  // line 1 is 10.0-11.2 s
    QVERIFY2(half > before, qPrintable(QStringLiteral("%1 -> %2").arg(before).arg(half)));
    QVERIFY(line > half);
    QCOMPARE(goldPixels(render(m, 9999)), goldPixels(render(m, 9600)));
}

void TestModernLyrics::crispAtEverySize()
{
    const ModernLyrics m = song();
    // 1366x768 at 80 % to 150 %, and a double-density display: drawn, never
    // blank, gold in proportion to the size.
    for (const double scale : {0.8, 1.0, 1.25, 1.5}) {
        const QSize size(int(1366 / scale), int(768 / scale));
        QVERIFY2(goldPixels(render(m, 11100, size)) > 100, qPrintable(QString::number(scale)));
    }
    const int single = goldPixels(render(m, 11100, {800, 450}, 1.0));
    const int doubled = goldPixels(render(m, 11100, {800, 450}, 2.0));
    QVERIFY2(doubled > single * 3, qPrintable(QStringLiteral("%1 vs %2").arg(single).arg(doubled)));
    QVERIFY(goldPixels(render(m, 1000)) > 50);  // title page: the artist in gold
}

void TestModernLyrics::longWordsStayOnScreen()
{
    ModernLyrics m = song();
    m.lines[0] = line(10000, {QString(60, QLatin1Char('W'))}, 1000);
    m.lines[1] = line(12000, {QStringLiteral("and"), QString(40, QLatin1Char('M')), QStringLiteral("more")});
    for (const double scale : {0.8, 1.0, 1.25, 1.5}) {
        const QSize size(int(1366 / scale), int(768 / scale));
        const QImage image = render(m, 10500, size);
        // Letters are drawn, and none touch the sides of the screen.
        int lit = 0, edge = 0;
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                const QColor c = image.pixelColor(x, y);
                if (c.red() + c.green() + c.blue() > 400) {
                    ++lit;
                    edge += x < image.width() / 50 || x >= image.width() - image.width() / 50;
                }
            }
        }
        QVERIFY2(lit > 200, qPrintable(QString::number(scale)));
        QCOMPARE(edge, 0);
    }
}

QTEST_MAIN(TestModernLyrics)
#include "tst_modernlyrics.moc"
