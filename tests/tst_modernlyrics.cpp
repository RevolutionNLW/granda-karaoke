// Modern lyrics (.fkslyrics): the format, its checks, what is on screen when,
// and the painting. Invented lyrics only.
#include "lyrics/FksIntro.h"
#include "lyrics/LyricsPainter.h"
#include "lyrics/ModernLyrics.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineF>
#include <QPainter>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>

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

// Back-to-back lines (invented words), 2.4 s each with a short breath.
ModernLyrics verses(int lines, qint64 from = 10000, qint64 breathMs = 300)
{
    ModernLyrics m = song();
    m.lines.clear();
    m.sections.clear();
    m.countIns.clear();
    const QStringList words = {QStringLiteral("we"), QStringLiteral("walk"), QStringLiteral("along"),
                               QStringLiteral("the"), QStringLiteral("river"), QStringLiteral("road")};
    qint64 t = from;
    for (int i = 0; i < lines; ++i) {
        m.lines.append(line(t, words));
        t = m.lines.last().endMs + breathMs;
    }
    m.durationMs = t + 5000;
    return m;
}

// Gold pixels inside a rectangle.
int goldIn(const QImage& image, const QRectF& r)
{
    return goldPixels(image.copy(r.toAlignedRect().intersected(image.rect())));
}

} // namespace

class TestModernLyrics : public QObject {
    Q_OBJECT

private slots:
    void roundTrip();
    void theOriginalKeyIsOptional();
    void doubtfulFilesAreRefused();
    void sidecarIsFoundBesideTheMp3();
    void mp3AudioIgnoresTags();
    void whatIsOnScreenWhen();
    void countInDotsFollowTheBeats();
    void goldNeverRunsAhead();
    void crispAtEverySize();
    void longWordsStayOnScreen();
    void fourLinesStayStillAsAPage();
    void sungLinesStayGoldUntilThePageEnds();
    void wordsTurnGoldOneByOne();
    void theNextPageComesWhenThePageIsSung();
    void breaksAndCountInsStartAPage();
    void pagesAreEvenAndKeepToTheirLines();
    void longLinesMakeSmallerPages();
    void longTitlesFitTheScreen();
    void handTimedWordsAreShownAsTimed();
    void thePageTurnsAtTheLastWordNotTheLineEnd();
    void aWordWiderThanTheScreenIsCutNotShrunk();
    void veryLongTitlesKeepEveryLetter();
    void theBreakShowsItsOwnLabel();
    void keptLayoutPaintsTheSame();
    void aLineStartingBeforeItsFirstWordWaitsForIt();
    void aCutWordTurnsGoldLetterByLetter();
    void theLongestTitlesStayOnTheSmallestScreen();
    void keptLayoutFollowsTheAreaWhenItMoves();
    void snapshots();
    void theFksOpeningComesBeforeTheMusic();
    void theLogoSettlesInACornerAfterTheOpening();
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

void TestModernLyrics::theOriginalKeyIsOptional()
{
    // Absent from a file without one (and files from before it existed read
    // as before); written in the program's spelling; one that cannot be read
    // is left out, never a reason to refuse the lyrics.
    ModernLyrics m = song();
    QVERIFY(!QJsonDocument::fromJson(serialize(m)).object().contains(QStringLiteral("originalKey")));
    ModernLyrics back;
    QString error;
    QVERIFY2(parse(serialize(m), &back, &error), qPrintable(error));
    QVERIFY(back.originalKey.isEmpty());
    m.originalKey = QStringLiteral("A# minor");
    QJsonObject root = QJsonDocument::fromJson(serialize(m)).object();
    QCOMPARE(root.value(QStringLiteral("originalKey")).toString(), QStringLiteral("Bbm"));
    QCOMPARE(root.value(QStringLiteral("version")).toInt(), 1);
    QVERIFY2(parse(serialize(m), &back, &error), qPrintable(error));
    QCOMPARE(back.originalKey, QStringLiteral("Bbm"));
    root.insert(QStringLiteral("originalKey"), QStringLiteral("not a key"));
    QVERIFY2(parse(QJsonDocument(root).toJson(), &back, &error), qPrintable(error));
    QVERIFY(back.originalKey.isEmpty());
    root.insert(QStringLiteral("originalKey"), 7);
    QVERIFY2(parse(QJsonDocument(root).toJson(), &back, &error), qPrintable(error));
    QVERIFY(back.originalKey.isEmpty());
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
    s = screenAt(m, 12500);                                // line 2 (12.0-13.2 s): the page stays still
    QCOMPARE(s.firstLine, 0);
    QCOMPARE(s.lineCount, 2);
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

void TestModernLyrics::fourLinesStayStillAsAPage()
{
    const ModernLyrics m = verses(8);
    const QList<Page> pages = pagesOf(m);
    QCOMPARE(pages.size(), 2);
    QCOMPARE(pages[0].firstLine, 0);
    QCOMPARE(pages[0].lineCount, 4);
    QCOMPARE(pages[1].firstLine, 4);
    QCOMPARE(pages[1].lineCount, 4);
    // All the time the first four lines are sung: the same four lines, each
    // in exactly the same place (nothing moves up as a line finishes).
    const QRectF screen(0, 0, 1366, 768);
    const PageLayout first = pageLayoutAt(m, screen, m.lines[0].startMs);
    QCOMPARE(first.rows.size(), 4);
    for (int i = 0; i < 4; ++i)
        QCOMPARE(first.rows[i].line, i);
    for (int i = 1; i < 4; ++i)
        QVERIFY(first.rows[i].rect.top() > first.rows[i - 1].rect.bottom());  // in order, never overlapping
    for (qint64 t = m.lines[0].startMs; t < m.lines[3].endMs; t += 97) {
        const ScreenState s = screenAt(m, t);
        QCOMPARE(s.firstLine, 0);
        QCOMPARE(s.lineCount, 4);
        const PageLayout now = pageLayoutAt(m, screen, t);
        QCOMPARE(now.rows.size(), first.rows.size());
        for (int i = 0; i < now.rows.size(); ++i)
            QCOMPARE(now.rows[i].rect, first.rows[i].rect);
        QCOMPARE(now.pixels, first.pixels);
    }
    // Every row on the screen, letters a good size on Frankie's laptop.
    for (const LyricRow& r : first.rows)
        QVERIFY(screen.contains(r.rect));
    QVERIFY2(first.pixels >= 40, qPrintable(QString::number(first.pixels)));
}

void TestModernLyrics::sungLinesStayGoldUntilThePageEnds()
{
    const ModernLyrics m = verses(8);
    const QRectF screen(0, 0, 1366, 768);
    const PageLayout layout = pageLayoutAt(m, screen, m.lines[0].startMs);
    // Singing the fourth line: the first three are still there, all gold;
    // the fourth partly.
    const qint64 at = m.lines[3].startMs + 1000;
    const QImage image = render(m, at);
    for (int i = 0; i < 3; ++i) {
        const int gold = goldIn(image, layout.rows[i].rect);
        QVERIFY2(gold > 2000, qPrintable(QStringLiteral("line %1: %2").arg(i).arg(gold)));
    }
    const int fourth = goldIn(image, layout.rows[3].rect);
    QVERIFY(fourth > 0);
    QVERIFY(fourth < goldIn(image, layout.rows[0].rect));
    // Before the page is finished nothing of the next page shows.
    QCOMPARE(screenAt(m, m.lines[3].endMs - 1).firstLine, 0);
}

void TestModernLyrics::wordsTurnGoldOneByOne()
{
    const ModernLyrics m = verses(4);
    const QRectF screen(0, 0, 1366, 768);
    const PageLayout layout = pageLayoutAt(m, screen, m.lines[0].startMs);
    const QRectF row = layout.rows[0].rect;
    // More gold word after word, and never ahead of the voice: just before
    // a word starts, there is exactly as much as when the word before ended.
    int last = -1;
    for (int w = 0; w < m.lines[0].words.size(); ++w) {
        const Word& word = m.lines[0].words[w];
        const int atStart = goldIn(render(m, word.startMs), row);
        const int halfway = goldIn(render(m, (word.startMs + word.endMs) / 2), row);
        const int atEnd = goldIn(render(m, word.endMs), row);
        QVERIFY2(atStart >= last, qPrintable(QStringLiteral("word %1").arg(w)));
        QVERIFY2(halfway > atStart, qPrintable(QStringLiteral("word %1: %2 -> %3").arg(w).arg(atStart).arg(halfway)));
        QVERIFY2(atEnd > halfway, qPrintable(QStringLiteral("word %1").arg(w)));
        last = atEnd;
    }
    // The second line has none yet.
    QCOMPARE(goldIn(render(m, m.lines[0].endMs - 1), layout.rows[1].rect), 0);
}

void TestModernLyrics::theNextPageComesWhenThePageIsSung()
{
    // A short breath between pages: the next page comes as the last word of
    // the page ends, not before, and without waiting.
    ModernLyrics m = verses(8, 10000, 1500);
    const QList<Page> pages = pagesOf(m);
    QCOMPARE(pages.size(), 2);
    QCOMPARE(pages[0].endMs, m.lines[3].endMs);
    QCOMPARE(pages[1].showMs, m.lines[3].endMs);
    QCOMPARE(screenAt(m, m.lines[3].endMs - 1).firstLine, 0);
    QCOMPARE(screenAt(m, m.lines[3].endMs).firstLine, 4);
    QCOMPARE(screenAt(m, m.lines[3].endMs).lineCount, 4);
    QVERIFY(!screenAt(m, m.lines[3].endMs).instrumental);
    // A pause of seven seconds (not a break): still at once, so there is
    // time to read ahead, and never an empty screen.
    m = verses(8, 10000, 7000);
    QCOMPARE(pagesOf(m)[1].showMs, m.lines[3].endMs);
    QCOMPARE(screenAt(m, m.lines[3].endMs + 100).firstLine, 4);
    QVERIFY(!screenAt(m, m.lines[3].endMs + 100).instrumental);
    // A line that starts before the page's last word has ended (sung over
    // it) brings its page in with it.
    m = verses(8, 10000, 300);
    m.lines[4].startMs = m.lines[3].endMs - 200;
    m.lines[4].words[0].startMs = m.lines[4].startMs;
    const QList<Page> overlapping = pagesOf(m);
    QCOMPARE(overlapping[1].firstLine, 4);
    QCOMPARE(screenAt(m, m.lines[4].startMs).firstLine, 4);
    // After the last page: nothing.
    QCOMPARE(screenAt(m, m.lines.last().endMs).firstLine, -1);
}

void TestModernLyrics::breaksAndCountInsStartAPage()
{
    // Two lines, a long instrumental, a count-in, two more lines.
    ModernLyrics m = verses(2);
    const qint64 back = 40000;
    m.lines.append(line(back, {QStringLiteral("and"), QStringLiteral("home"), QStringLiteral("again")}));
    m.lines.append(line(back + 1500, {QStringLiteral("we"), QStringLiteral("go")}));
    m.countIns = {{{back - 2000, back - 1500, back - 1000, back - 500}, back}};
    m.durationMs = 60000;
    const QList<Page> pages = pagesOf(m);
    QCOMPARE(pages.size(), 2);
    QCOMPARE(pages[0].lineCount, 2);
    QCOMPARE(pages[1].firstLine, 2);
    QVERIFY(pages[1].breakBefore);
    // During the break: the instrumental screen, no lines and no dots.
    const qint64 middle = (m.lines[1].endMs + back) / 2;
    QVERIFY(screenAt(m, middle).instrumental);
    QCOMPARE(screenAt(m, middle).firstLine, -1);
    // The page comes a few seconds before its first word, and its dots count
    // in above its first line.
    QCOMPARE(pages[1].showMs, back - 5000);
    const ScreenState counting = screenAt(m, back - 1200);
    QCOMPARE(counting.firstLine, 2);
    QCOMPARE(counting.countIn, 0);
    QCOMPARE(counting.dotsLeft, 2);
    QCOMPARE(screenAt(m, back).countIn, -1);
    const QImage image = render(m, back - 1200);
    const PageLayout layout = pageLayoutAt(m, QRectF(0, 0, 1366, 768), back - 1200);
    QVERIFY(goldIn(image, QRectF(0, 0, 1366, layout.rows[0].rect.top())) > 100);  // dots above the page
    QCOMPARE(goldIn(image, layout.rows[0].rect), 0);                              // not sung yet

    // A count-in into a line sung soon after the one before still starts a
    // page there (its dots stand above the line they lead into).
    ModernLyrics close = verses(6);
    const qint64 entrance = close.lines[3].startMs;
    close.countIns = {{{entrance - 1200, entrance - 800, entrance - 400}, entrance}};
    const QList<Page> cut = pagesOf(close);
    QCOMPARE(cut.size(), 2);
    QCOMPARE(cut[1].firstLine, 3);

    // A gap of over ten seconds without sections is a break too.
    ModernLyrics gap = verses(2);
    gap.lines.append(line(gap.lines[1].endMs + 12000, {QStringLiteral("later")}));
    QVERIFY(screenAt(gap, gap.lines[1].endMs + 3000).instrumental);
    QCOMPARE(screenAt(gap, gap.lines[2].startMs - 4000).firstLine, 2);
}

void TestModernLyrics::pagesAreEvenAndKeepToTheirLines()
{
    // Five lines: three and two, not four and one; nine: three pages of three.
    QList<Page> pages = pagesOf(verses(5));
    QCOMPARE(pages.size(), 2);
    QCOMPARE(pages[0].lineCount, 3);
    QCOMPARE(pages[1].lineCount, 2);
    pages = pagesOf(verses(9));
    QCOMPARE(pages.size(), 3);
    for (const Page& p : pages)
        QCOMPARE(p.lineCount, 3);
    // A real pause between lines is where a page ends.
    ModernLyrics paused = verses(6, 10000, 200);
    for (int i = 2; i < 6; ++i) {
        const qint64 shift = 3000;
        paused.lines[i].startMs += shift;
        paused.lines[i].endMs += shift;
        for (Word& w : paused.lines[i].words) {
            w.startMs += shift;
            w.endMs += shift;
        }
    }
    pages = pagesOf(paused);
    QCOMPARE(pages.size(), 2);
    QCOMPARE(pages[1].firstLine, 2);
    // Every line on exactly one page, in order, no page over four lines.
    for (const int n : {1, 2, 3, 4, 7, 11, 23}) {
        const ModernLyrics m = verses(n);
        int next = 0;
        for (const Page& p : pagesOf(m)) {
            QCOMPARE(p.firstLine, next);
            QVERIFY(p.lineCount >= 1 && p.lineCount <= 4);
            QVERIFY(p.endMs >= p.showMs);
            next += p.lineCount;
        }
        QCOMPARE(next, n);
    }
}

void TestModernLyrics::longLinesMakeSmallerPages()
{
    // Lines too long for one row on a laptop: fewer lines on a page, the
    // letters still a good size, nothing off the screen.
    ModernLyrics m = verses(8);
    for (Line& l : m.lines) {
        const QStringList words = QStringLiteral(
            "we walk along the river road and wander through the meadow while the evening light is fading slowly")
                                      .split(QLatin1Char(' '));
        l = line(l.startMs, words, 150);
    }
    for (int i = 1; i < m.lines.size(); ++i) {
        const qint64 shift = m.lines[i - 1].endMs + 300 - m.lines[i].startMs;
        m.lines[i].startMs += shift;
        m.lines[i].endMs += shift;
        for (Word& w : m.lines[i].words) {
            w.startMs += shift;
            w.endMs += shift;
        }
    }
    for (const QSize size : {QSize(1366, 768), QSize(1024, 768), QSize(1920, 1080), QSize(800, 450), QSize(320, 180)}) {
        const QRectF screen(QPointF(0, 0), QSizeF(size));
        const QList<Page> pages = pagesFor(m, screen.size());
        int lines = 0;
        for (const Page& p : pages) {
            lines += p.lineCount;
            const PageLayout layout = pageLayoutAt(m, screen, m.lines[p.firstLine].startMs);
            for (const LyricRow& r : layout.rows)
                QVERIFY2(screen.adjusted(0, 0, 1, 1).contains(r.rect),
                         qPrintable(QStringLiteral("%1x%2").arg(size.width()).arg(size.height())));
            QVERIFY2(layout.pixels >= std::min(size.height() / 12.5, size.width() / 24.0) * 0.99 || p.lineCount == 1,
                     qPrintable(QStringLiteral("%1 px at %2x%3").arg(layout.pixels).arg(size.width()).arg(size.height())));
        }
        QCOMPARE(lines, int(m.lines.size()));
        if (size == QSize(1366, 768))
            QVERIFY2(pages.size() > 2, qPrintable(QString::number(pages.size())));  // not 4 lines of 2 rows each
    }
}

void TestModernLyrics::longTitlesFitTheScreen()
{
    ModernLyrics m = song();
    m.title = QStringLiteral("Roses And Diamonds Of The Evening (Radio Edit) (Clean)");
    m.artist = QStringLiteral("The Extraordinarily Long Named Orchestra And Singers Of Somewhere");
    for (const QSize size : {QSize(1366, 768), QSize(1024, 768), QSize(1920, 1080), QSize(1280, 800),
                             QSize(800, 450), QSize(320, 180)}) {
        const QRectF screen(QPointF(0, 0), QSizeF(size));
        const QString at = QStringLiteral("%1x%2").arg(size.width()).arg(size.height());
        const TitleLayout t = titleLayout(m, screen);
        QVERIFY2(!t.titleRows.isEmpty() && t.titleRows.size() <= 3, qPrintable(at));
        QVERIFY2(!t.artistRows.isEmpty() && t.artistRows.size() <= 2, qPrintable(at));
        // Every word kept (nothing cut off), in order.
        QCOMPARE(t.titleRows.join(QLatin1Char(' ')), m.title);
        QCOMPARE(t.artistRows.join(QLatin1Char(' ')), m.artist);
        // Inside the screen with a margin, and still big letters.
        for (const QRectF& r : t.rects)
            QVERIFY2(r.left() >= size.width() * 0.05 && r.right() <= size.width() * 0.95 && r.top() >= 0
                         && r.bottom() <= size.height(),
                     qPrintable(at));
        QVERIFY2(t.titlePixels >= std::max(14.0, std::min(size.height() / 11.0, size.width() / 18.0)) * 0.75,
                 qPrintable(at + QStringLiteral(" %1 px").arg(t.titlePixels)));
        QVERIFY2(t.titlePixels > t.artistPixels, qPrintable(at));
        // Brackets are not broken across rows where they fit on one.
        for (const QString& row : t.titleRows)
            QVERIFY2(row.count(QLatin1Char('(')) == row.count(QLatin1Char(')')), qPrintable(at + QLatin1Char(' ') + row));
        // And painted that way: nothing at the sides.
        const QImage image = render(m, 1000, size);
        int edge = 0;
        for (int y = 0; y < image.height(); ++y) {
            for (const int x : {0, 1, image.width() - 2, image.width() - 1}) {
                const QColor c = image.pixelColor(x, y);
                edge += c.red() + c.green() + c.blue() > 200;
            }
        }
        QCOMPARE(edge, 0);
    }
    // A short title stays on one row at full size.
    m.title = QStringLiteral("Morning Lane");
    const TitleLayout t = titleLayout(m, QRectF(0, 0, 1366, 768));
    QCOMPARE(t.titleRows, QStringList{m.title});
    QVERIFY(qAbs(t.titlePixels - std::min(768 / 11.0, 1366 / 18.0) * 1.15) < 1.0);
}

void TestModernLyrics::handTimedWordsAreShownAsTimed()
{
    // A line placed by hand with its words timed (uneven, as sung): each
    // word turns gold at its own time, not evenly across the line.
    ModernLyrics m = verses(4);
    Line& l = m.lines[1];
    const qint64 s = l.startMs;
    const QList<qint64> starts = {s, s + 120, s + 900, s + 1000, s + 1900, s + 2050};
    for (int i = 0; i < l.words.size(); ++i) {
        l.words[i].startMs = starts[i];
        l.words[i].endMs = i + 1 < starts.size() ? starts[i + 1] : l.endMs;
    }
    const PageLayout layout = pageLayoutAt(m, QRectF(0, 0, 1366, 768), s);
    const QRectF row = layout.rows[1].rect;
    for (int i = 0; i + 1 < starts.size(); ++i) {
        // No more gold just before the next word than as it starts.
        const int before = goldIn(render(m, starts[i + 1] - 1), row);
        const int start = goldIn(render(m, starts[i + 1]), row);
        QVERIFY2(start - before < 40, qPrintable(QStringLiteral("word %1: %2 -> %3").arg(i + 1).arg(before).arg(start)));
        QVERIFY(goldIn(render(m, starts[i + 1] + 50), row) > before);
    }
    // Paging reads the times, never changes them.
    const ModernLyrics copy = m;
    (void)pagesOf(m);
    (void)pagesFor(m, QSizeF(1366, 768));
    QCOMPARE(serialize(m), serialize(copy));
}

void TestModernLyrics::thePageTurnsAtTheLastWordNotTheLineEnd()
{
    // The page's last line is given an end two seconds after its last word
    // (allowed): the next page still comes as the word ends.
    ModernLyrics m = verses(8, 10000, 3000);
    const qint64 lastWord = m.lines[3].words.last().endMs;
    m.lines[3].endMs = lastWord + 2000;
    const QList<Page> pages = pagesOf(m);
    QCOMPARE(pages[1].firstLine, 4);
    QCOMPARE(pages[0].endMs, lastWord);
    QCOMPARE(screenAt(m, lastWord - 1).firstLine, 0);
    QCOMPARE(screenAt(m, lastWord).firstLine, 4);
}

void TestModernLyrics::aWordWiderThanTheScreenIsCutNotShrunk()
{
    // The longest word a file may hold, in a page of ordinary lines: it goes
    // over several rows (every letter on the screen, gold in turn); the
    // other lines keep their usual size.
    ModernLyrics m = verses(4);
    m.lines[1] = line(m.lines[1].startMs, {QStringLiteral("and"), QString(kMaxWordLength, QLatin1Char('W')),
                                          QStringLiteral("more")}, 600);
    for (int i = 2; i < 4; ++i) {
        const qint64 shift = m.lines[i - 1].endMs + 300 - m.lines[i].startMs;
        m.lines[i].startMs += shift;
        m.lines[i].endMs += shift;
        for (Word& w : m.lines[i].words) {
            w.startMs += shift;
            w.endMs += shift;
        }
    }
    for (const QSize size : {QSize(1366, 768), QSize(1920, 1080), QSize(640, 360), QSize(320, 180)}) {
        const QString at = QStringLiteral("%1x%2").arg(size.width()).arg(size.height());
        const QRectF screen(QPointF(0, 0), QSizeF(size));
        const double usual = std::max(12.0, std::min(size.height() / 12.5, size.width() / 24.0));
        int lines = 0;
        for (const Page& p : pagesFor(m, screen.size())) {
            lines += p.lineCount;
            const PageLayout layout = pageLayoutAt(m, screen, m.lines[p.firstLine].startMs);
            for (const LyricRow& r : layout.rows)
                QVERIFY2(r.rect.left() >= 0 && r.rect.right() <= size.width() && r.rect.top() >= 0
                             && r.rect.bottom() <= size.height(),
                         qPrintable(at));
            // The page with the long word: on its own, only as much smaller as
            // its height needs; every other page the usual size.
            const bool long_ = p.firstLine <= 1 && p.firstLine + p.lineCount > 1;
            if (long_)
                QCOMPARE(p.lineCount, 1);
            QVERIFY2(layout.pixels >= (long_ ? std::max(8.0, usual * 0.5) : usual * 0.99),
                     qPrintable(at + QStringLiteral(" %1 px").arg(layout.pixels)));
        }
        QCOMPARE(lines, 4);
        // Painted: nothing at the very sides; the long word gold only as far
        // as it is sung (none of it before it starts, all of it after).
        const Word& word = m.lines[1].words[1];
        const QImage before = render(m, word.startMs, size);
        const QImage after = render(m, word.endMs, size);
        int edge = 0;
        for (int y = 0; y < after.height(); ++y) {
            for (const int x : {0, after.width() - 1}) {
                const QColor c = after.pixelColor(x, y);
                edge += c.red() + c.green() + c.blue() > 200;
            }
        }
        QCOMPARE(edge, 0);
        QVERIFY2(goldPixels(after) > goldPixels(before) + 50, qPrintable(at));
    }
}

void TestModernLyrics::veryLongTitlesKeepEveryLetter()
{
    ModernLyrics m = song();
    QStringList words;
    for (int i = 0; words.join(QLatin1Char(' ')).size() < 300; ++i)
        words.append(QStringLiteral("Evening%1").arg(i));
    const QString longTitle = words.join(QLatin1Char(' '));
    const QString unbroken = QString(kMaxWordLength, QLatin1Char('M'));
    const auto letters = [](QString text) { return text.remove(QLatin1Char(' ')); };
    for (const auto& [title, artist] : {std::pair{longTitle, QStringLiteral("Kestrel Lane")},
                                        std::pair{unbroken, unbroken}}) {
        m.title = title;
        m.artist = artist;
        for (const QSize size : {QSize(1366, 768), QSize(640, 360), QSize(320, 180)}) {
            const QString at = QStringLiteral("%1x%2").arg(size.width()).arg(size.height());
            const TitleLayout t = titleLayout(m, QRectF(QPointF(0, 0), QSizeF(size)));
            QCOMPARE(letters(t.titleRows.join(QString())), letters(title));
            QCOMPARE(letters(t.artistRows.join(QString())), letters(artist));
            for (const QRectF& r : t.rects)
                QVERIFY2(r.left() >= 0 && r.right() <= size.width() && r.top() >= 0 && r.bottom() <= size.height(),
                         qPrintable(at));
            for (const QString& row : t.titleRows + t.artistRows)
                QVERIFY2(!row.contains(QChar(0x2026)), qPrintable(at));  // nothing left out
        }
    }
}

void TestModernLyrics::theBreakShowsItsOwnLabel()
{
    ModernLyrics m = verses(2);
    m.lines.append(line(40000, {QStringLiteral("back")}));
    const Section verse{QStringLiteral("verse"), 14000, 30000, QStringLiteral("Second Verse")};
    const Section solo{QStringLiteral("instrumental"), 16000, 34000, QStringLiteral("Guitar Solo")};
    for (const QList<Section>& order : {QList<Section>{verse, solo}, QList<Section>{solo, verse}}) {
        m.sections = order;
        QVERIFY(screenAt(m, 20000).instrumental);
        // The label drawn is the instrumental's: compare with the same song
        // whose only section is that instrumental.
        ModernLyrics only = m;
        only.sections = {solo};
        QCOMPARE(render(m, 20000), render(only, 20000));
    }
}

void TestModernLyrics::keptLayoutPaintsTheSame()
{
    // Painting from the kept layout (as the player does on every tick) is
    // exactly painting afresh, also after the size or the song changes.
    ModernLyrics m = verses(9);
    m.title = QStringLiteral("Roses And Diamonds Of The Evening (Radio Edit) (Clean)");
    PageCache cache;
    for (const QSize size : {QSize(1366, 768), QSize(640, 360)}) {
        for (const qint64 at : {qint64(1000), m.lines[0].startMs + 500, m.lines[5].startMs + 900, m.lines[8].endMs - 1}) {
            QImage kept(size, QImage::Format_ARGB32_Premultiplied);
            QPainter p(&kept);
            paintLyrics(p, QRectF(QPointF(0, 0), QSizeF(size)), m, at, {}, &cache);
            p.end();
            QCOMPARE(kept, render(m, at, size));
        }
    }
    ModernLyrics other = verses(3);
    cache.clear();
    QImage kept(QSize(1366, 768), QImage::Format_ARGB32_Premultiplied);
    QPainter p(&kept);
    paintLyrics(p, QRectF(0, 0, 1366, 768), other, other.lines[0].startMs, {}, &cache);
    p.end();
    QCOMPARE(kept, render(other, other.lines[0].startMs));
}

void TestModernLyrics::aLineStartingBeforeItsFirstWordWaitsForIt()
{
    // A line given a start ten seconds before its first word (allowed): the
    // silence is a break, and the page comes a few seconds before the word.
    ModernLyrics m = song();
    m.sections.clear();
    m.countIns.clear();
    Line first = line(3000, {QStringLiteral("early"), QStringLiteral("words")}, 2500);  // sung 3-8 s
    first.endMs = 10000;
    Line second = line(20000, {QStringLiteral("late"), QStringLiteral("words")});
    second.startMs = 10000;
    m.lines = {first, second};
    const QList<Page> pages = pagesOf(m);
    QCOMPARE(pages.size(), 2);
    QCOMPARE(pages[0].endMs, qint64(8000));
    QVERIFY(pages[1].breakBefore);
    QCOMPARE(pages[1].showMs, qint64(15000));
    QVERIFY(screenAt(m, 12000).instrumental);
    QCOMPARE(screenAt(m, 15000).firstLine, 1);
}

void TestModernLyrics::aCutWordTurnsGoldLetterByLetter()
{
    // A word wider than the screen, of plain and accented letters and emoji
    // (a surrogate pair): cut between letters, every
    // letter shown once, and as much of it gold as the word's progress.
    QString word;
    // Mostly plain letters (one character each), with two-character letters
    // only near the start (an emoji, accented letters): however the word is
    // cut into rows, the rows differ in characters per letter.
    for (int i = 0; i < 40; ++i)
        word += i == 1 || i == 4 ? QString::fromUtf8("\xF0\x9F\x8E\xB5")
                : i == 2 || i == 6 ? QString(QLatin1Char('e')) + QChar(0x0301)
                                   : QStringLiteral("w");
    QCOMPARE(letterCount(word), 40);
    ModernLyrics m = verses(1);
    m.lines[0] = line(10000, {word}, 4000);
    const QRectF screen(0, 0, 640, 360);
    QList<QPair<QString, double>> rows = wordRowsAt(m, screen, 0, 0, 10000);
    QVERIFY2(rows.size() >= 2, qPrintable(QString::number(rows.size())));
    QString shown;
    for (const auto& row : rows)
        shown += row.first;
    QCOMPARE(shown, word);
    for (const double share : {0.0, 0.1, 0.25, 0.5, 0.62, 0.9, 1.0}) {
        rows = wordRowsAt(m, screen, 0, 0, 10000 + qint64(share * 4000));
        double gold = 0;
        bool before = true;  // every row before a partly gold one is all gold
        for (const auto& row : rows) {
            gold += row.second * letterCount(row.first);
            if (!before)
                QCOMPARE(row.second, 0.0);
            before = row.second >= 1.0;
        }
        QVERIFY2(qAbs(gold - share * 40) < 1e-6, qPrintable(QStringLiteral("%1: %2").arg(share).arg(gold)));
    }
}

void TestModernLyrics::theLongestTitlesStayOnTheSmallestScreen()
{
    // The longest title and artist a file may hold, without a space, on the
    // smallest preview: every letter, all of it on the screen.
    ModernLyrics m = song();
    m.title = QString(300, QLatin1Char('W'));
    m.artist = QString(300, QLatin1Char('M'));
    for (const QSize size : {QSize(160, 90), QSize(320, 180), QSize(1366, 768)}) {
        const QString at = QStringLiteral("%1x%2").arg(size.width()).arg(size.height());
        const TitleLayout t = titleLayout(m, QRectF(QPointF(0, 0), QSizeF(size)));
        QCOMPARE(t.titleRows.join(QString()), m.title);
        QCOMPARE(t.artistRows.join(QString()), m.artist);
        for (const QRectF& r : t.rects)
            QVERIFY2(r.left() >= 0 && r.right() <= size.width() && r.top() >= 0 && r.bottom() <= size.height(),
                     qPrintable(at + QStringLiteral(" %1,%2 %3x%4").arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height())));
    }
}

void TestModernLyrics::keptLayoutFollowsTheAreaWhenItMoves()
{
    // The preview's picture moves inside its window (same size, new place):
    // what is kept follows it.
    ModernLyrics m = verses(4);
    PageCache cache;
    const QSize canvas(400, 300);
    for (const qint64 at : {qint64(1000), m.lines[1].startMs + 300}) {
        for (const QRectF& area : {QRectF(0, 10, 320, 180), QRectF(0, 60, 320, 180), QRectF(40, 60, 320, 180)}) {
            QImage kept(canvas, QImage::Format_ARGB32_Premultiplied);
            kept.fill(Qt::black);
            QPainter p(&kept);
            paintLyrics(p, area, m, at, {}, &cache);
            p.end();
            QImage fresh(canvas, QImage::Format_ARGB32_Premultiplied);
            fresh.fill(Qt::black);
            QPainter q(&fresh);
            paintLyrics(q, area, m, at);
            q.end();
            QCOMPARE(kept, fresh);
        }
    }
}

void TestModernLyrics::snapshots()
{
    // For looking at by eye: FKS_SNAPSHOT_DIR=<folder>.
    const QString folder = qEnvironmentVariable("FKS_SNAPSHOT_DIR");
    if (folder.isEmpty())
        QSKIP("FKS_SNAPSHOT_DIR not set");
    ModernLyrics m = verses(8);
    m.title = QStringLiteral("Roses And Diamonds Of The Evening (Radio Edit) (Clean)");
    m.artist = QStringLiteral("Kestrel Lane");
    m.lines[2] = line(m.lines[2].startMs, QStringLiteral("and every little window shines a golden light for you tonight")
                                              .split(QLatin1Char(' ')), 200);
    const QList<QPair<QString, qint64>> moments = {{QStringLiteral("title"), 1000},
                                                   {QStringLiteral("line1"), m.lines[0].startMs + 900},
                                                   {QStringLiteral("line4"), m.lines[3].startMs + 1200},
                                                   {QStringLiteral("page2"), m.lines[4].startMs + 300}};
    for (const QSize size : {QSize(1366, 768), QSize(1920, 1080), QSize(1024, 768), QSize(640, 360)}) {
        for (const auto& [name, at] : moments)
            render(m, at, size).save(QDir(folder).filePath(
                QStringLiteral("modern-%1x%2-%3.png").arg(size.width()).arg(size.height()).arg(name)));
    }
    // The FKS opening through its length.
    ModernLyrics opening = m;
    opening.introMs = kFksIntroMs;
    opening.intro = QString::fromLatin1(kFksIntroStyle);
    for (const QSize size : {QSize(1920, 1080), QSize(1024, 768)}) {
        for (const qint64 at : {kFksIntroMs / 6, kFksIntroMs / 3, kFksIntroMs * 17 / 30, kFksIntroMs * 23 / 30,
                                kFksIntroMs * 28 / 30})
            render(opening, at, size).save(QDir(folder).filePath(
                QStringLiteral("opening-%1x%2-%3ms.png").arg(size.width()).arg(size.height()).arg(at)));
        // The logo moving into its corner, and settled there.
        for (const qint64 after : {qint64(0), qint64(160), qint64(325), qint64(490), kFksCornerMoveMs, qint64(3650)})
            render(opening, kFksIntroMs - kFksCornerMoveMs + after, size).save(QDir(folder).filePath(
                QStringLiteral("corner-%1x%2-%3ms.png").arg(size.width()).arg(size.height()).arg(kFksIntroMs - kFksCornerMoveMs + after)));
    }
}


void TestModernLyrics::theFksOpeningComesBeforeTheMusic()
{
    // A song with the opening: every time is already kFksIntroMs later (as
    // the Song Maker writes it); the card is shown until then, the song's
    // title page after it.
    ModernLyrics m = song();
    QVERIFY(screenAt(m, 0).titlePage);
    m.durationMs += kFksIntroMs;
    for (Line& l : m.lines) {
        l.startMs += kFksIntroMs;
        l.endMs += kFksIntroMs;
        for (Word& w : l.words) {
            w.startMs += kFksIntroMs;
            w.endMs += kFksIntroMs;
        }
    }
    for (Section& s : m.sections) {
        s.startMs += kFksIntroMs;
        s.endMs += kFksIntroMs;
    }
    for (CountIn& c : m.countIns) {
        for (qint64& b : c.beatsMs)
            b += kFksIntroMs;
        c.entranceMs += kFksIntroMs;
    }
    for (TimingAnchor& a : m.timing.anchors)
        a.ms += kFksIntroMs;
    m.introMs = kFksIntroMs;
    m.intro = QString::fromLatin1(kFksIntroStyle);
    QVERIFY(screenAt(m, 0).fksIntro);
    QVERIFY(screenAt(m, kFksIntroMs - 1).fksIntro);
    QVERIFY(!screenAt(m, kFksIntroMs).fksIntro);
    QVERIFY(screenAt(m, kFksIntroMs).titlePage);
    // Kept through the file, and only within limits.
    ModernLyrics back;
    QString error;
    QVERIFY2(parse(serialize(m), &back, &error), qPrintable(error));
    QCOMPARE(back.introMs, kFksIntroMs);
    QCOMPARE(back.intro, m.intro);
    m.introMs = kMaxIntroMs + 1;
    QVERIFY(!parse(serialize(m), &back, &error));
    m.introMs = kFksIntroMs;
    // Without the opening (or an opening this program does not know): no card.
    ModernLyrics plain = m;
    plain.intro = QStringLiteral("other");
    QVERIFY(!screenAt(plain, 1000).fksIntro);
    QVERIFY(!screenAt(song(), 1000).fksIntro);

    // The approved logo is in the program, and the card shows it: bright in
    // the middle once it has come up, dark again just before the music.
    QVERIFY(!fksLogo().isNull());
    QCOMPARE(fksLogo().size(), QSize(512, 512));
    const auto lit = [&m](qint64 at) {
        QImage image(640, 360, QImage::Format_ARGB32_Premultiplied);
        QPainter p(&image);
        paintLyrics(p, QRectF(0, 0, 640, 360), m, at);
        p.end();
        int n = 0;
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                n += qGray(image.pixel(x, y)) > 80;
        return n;
    };
    QVERIFY(lit(0) < 50);
    // Fully shown from half-way until the closing fade (at 85 %).
    const int shown = lit(kFksIntroMs * 6 / 10);
    QVERIFY2(shown > 3000, qPrintable(QString::number(shown)));
    QVERIFY(lit(kFksIntroMs - 20) < shown / 20);
    const FksIntroState middle = fksIntroStateAt(kFksIntroMs * 6 / 10);
    QCOMPARE(middle.logo, 1.0);
    QCOMPARE(middle.name, 1.0);
    QCOMPARE(fksIntroStateAt(kFksIntroMs).fade, 0.0);
}

void TestModernLyrics::theLogoSettlesInACornerAfterTheOpening()
{
    // A song as the Song Maker writes it with the opening.
    ModernLyrics m = song();
    m.durationMs += kFksIntroMs;
    for (Line& l : m.lines) {
        l.startMs += kFksIntroMs;
        l.endMs += kFksIntroMs;
        for (Word& w : l.words) {
            w.startMs += kFksIntroMs;
            w.endMs += kFksIntroMs;
        }
    }
    for (Section& s : m.sections) {
        s.startMs += kFksIntroMs;
        s.endMs += kFksIntroMs;
    }
    for (CountIn& c : m.countIns) {
        for (qint64& b : c.beatsMs)
            b += kFksIntroMs;
        c.entranceMs += kFksIntroMs;
    }
    for (TimingAnchor& a : m.timing.anchors)
        a.ms += kFksIntroMs;
    m.introMs = kFksIntroMs;
    m.intro = QString::fromLatin1(kFksIntroStyle);

    for (const QSize size : {QSize(1920, 1080), QSize(1366, 768), QSize(1280, 800), QSize(1024, 768),
                             QSize(1080, 1920), QSize(640, 360)}) {
        const QRectF area(QPointF(0, 0), QSizeF(size));
        const QString at = QStringLiteral("%1x%2").arg(size.width()).arg(size.height());
        // Not before the end of the opening (the card is unchanged).
        const qint64 moveFrom = kFksIntroMs - kFksCornerMoveMs;
        for (qint64 t = 0; t < moveFrom; t += 250)
            QCOMPARE(fksCornerLogoFor(m, area, t).opacity, 0.0);
        // It leaves the card from where the card shows it, as visible as the
        // card shows it then, and moves by the song's position alone.
        const FksCornerLogo start = fksCornerLogoFor(m, area, moveFrom);
        QCOMPARE(start.rect, fksIntroLogoRect(area));
        const FksIntroState card = fksIntroStateAt(moveFrom);
        QCOMPARE(start.opacity, card.fade * card.logo);
        const FksCornerLogo half = fksCornerLogoFor(m, area, moveFrom + kFksCornerMoveMs / 2);
        const QRectF corner = fksCornerRect(area, 0);
        QVERIFY2(half.rect.width() < start.rect.width() && half.rect.width() > corner.width(), qPrintable(at));
        // The same at the same position however it was reached (a seek back
        // or a restart).
        QCOMPARE(fksCornerLogoFor(m, area, moveFrom + kFksCornerMoveMs / 2).rect, half.rect);
        // One smooth move: never out of sight, never dimmer than at either
        // end, and no jump between one frame (10 ms) and the next.
        QRectF before = start.rect;
        for (qint64 t = moveFrom; t <= kFksIntroMs; t += 10) {
            const FksCornerLogo logo = fksCornerLogoFor(m, area, t);
            QVERIFY2(logo.opacity >= std::min(start.opacity, kFksCornerOpacity) - 1e-9,
                     qPrintable(QStringLiteral("%1 at %2 ms").arg(at).arg(t)));
            QVERIFY2(QLineF(logo.rect.center(), before.center()).length() < 0.03 * area.width()
                         && std::abs(logo.rect.width() - before.width()) < 0.02 * area.width(),
                     qPrintable(QStringLiteral("%1 at %2 ms").arg(at).arg(t)));
            before = logo.rect;
        }
        // Settled in its corner when the opening ends, before any words show.
        QCOMPARE(fksCornerLogoFor(m, area, kFksIntroMs).rect, corner);
        // Then small, in the top right, for the rest of the song, never over
        // anything the screen shows.
        for (qint64 t = kFksIntroMs; t <= m.durationMs; t += 50) {
            const FksCornerLogo logo = fksCornerLogoFor(m, area, t);
            QVERIFY2(logo.corner == 0, qPrintable(QStringLiteral("%1 at %2 ms").arg(at).arg(t)));
            QCOMPARE(logo.opacity, kFksCornerOpacity);
            QCOMPARE(logo.rect, corner);
            QVERIFY(corner.width() <= 0.05 * std::min(area.width(), area.height()) + 12);
            for (const QRectF& shown : shownRectsAt(m, area, t))
                QVERIFY2(!shown.intersects(logo.rect), qPrintable(QStringLiteral("%1 at %2 ms").arg(at).arg(t)));
        }
    }

    // Painted: gold in the corner once settled, with the lyrics as before.
    const QRectF area(0, 0, 1366, 768);
    const qint64 settled = kFksIntroMs + 500;
    const QImage image = render(m, settled);
    QVERIFY(goldPixels(image.copy(fksCornerRect(area, 0).toAlignedRect())) > 10);
    ModernLyrics plain = m;
    plain.intro.clear();
    QCOMPARE(goldPixels(render(plain, settled).copy(fksCornerRect(area, 0).toAlignedRect())), 0);

    // Settled only once the move is over (then drawn from a copy scaled
    // for its size), and sharp on a double-density screen too.
    QVERIFY(!fksCornerLogoFor(m, area, kFksIntroMs - 1).settled);
    QVERIFY(fksCornerLogoFor(m, area, kFksIntroMs).settled);
    const QImage doubled = render(m, settled, area.size().toSize(), 2.0);
    QVERIFY(goldPixels(doubled.copy(QRectF(fksCornerRect(area, 0).topLeft() * 2, fksCornerRect(area, 0).size() * 2)
                                        .toAlignedRect())) > 40);

    // A song saved with the earlier 3-second opening: the same move, at the
    // end of its own opening.
    ModernLyrics legacy = m;
    legacy.introMs = kFksIntroMsBeforeRecorded;
    QCOMPARE(fksCornerLogoFor(legacy, area, legacy.introMs - kFksCornerMoveMs - 1).opacity, 0.0);
    QCOMPARE(fksCornerLogoFor(legacy, area, legacy.introMs - kFksCornerMoveMs).rect, fksIntroLogoRect(area));
    QVERIFY(fksCornerLogoFor(legacy, area, legacy.introMs).settled);

    // Another corner when the first is taken; none (not shown) when all are.
    const QRectF topRight = fksCornerRect(area, 0);
    const FksCornerLogo moved = fksCornerLogoAt(area, kFksIntroMs + 1000, kFksIntroMs, {topRight});
    QCOMPARE(moved.corner, 1);
    QCOMPARE(moved.rect, fksCornerRect(area, 1));
    QCOMPARE(fksCornerLogoAt(area, kFksIntroMs + 1000, kFksIntroMs, {area}).opacity, 0.0);

    // Only songs with the FKS opening: a song without it (and every
    // commercial song) is shown exactly as before.
    for (const qint64 t : {qint64(0), qint64(3000), qint64(20000)})
        QCOMPARE(fksCornerLogoFor(song(), area, t).opacity, 0.0);
}

QTEST_MAIN(TestModernLyrics)
#include "tst_modernlyrics.moc"
