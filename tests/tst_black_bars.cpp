// Fit's trim of black bars burnt into the picture (docs/sizing.md, "Bars
// inside the picture"; src/sizing/BlackBars.h):
//
//  1. The rules, on made-up frames: letterbox and pillarbox bars are found
//     to the row; dark scenes, night shots, fades from black, black frames,
//     bars that change part-way (IMAX scenes), subtitles in a bar, greyish
//     or noisy bars, a still picture and too few frames never trim picture.
//  2. BarProbe on real clips (tests/data/make_bar_clips.py), headless: the
//     frames it takes from across a file give the same answers, in a
//     moment, and a later round takes off a trim that a scene with no bars
//     contradicts. A short clip with a keyframe or a few is looked at
//     between them too.
//  3. PictureTrim with the player: the picture is shown cropped, mpv
//     reports its new size, and the next file starts as stored; a file
//     with a crop of its own is left as that crop shows it.
//
// No display needed.

#include "SlowDrive.h"
#include "player/BarProbe.h"
#include "player/MpvPlayer.h"
#include "player/PictureTrim.h"
#include "sizing/BlackBars.h"

#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QPainter>
#include <QRandomGenerator>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <functional>

using namespace blackbars;

namespace {

QString media(const char *name)
{
    return QStringLiteral(VP_TEST_DATA_DIR "/") + QLatin1String(name);
}

constexpr QSize k169(640, 360);

/// A frame of `size`: black, with `picture` painted by `paint` (given the
/// image and the picture's rectangle).
QImage frame(QSize size, const QRect &picture, const std::function<void(QImage &, const QRect &)> &paint)
{
    QImage img(size, QImage::Format_RGB32);
    img.fill(Qt::black);
    paint(img, picture);
    return img;
}

/// A bright scene: a colour that differs with `seed`, filling `picture`,
/// and a light square somewhere in it.
std::function<void(QImage &, const QRect &)> bright(int seed)
{
    return [seed](QImage &img, const QRect &r) {
        QPainter p(&img);
        p.fillRect(r, QColor::fromHsv((seed * 47) % 360, 160, 150 + (seed * 13) % 90));
        p.fillRect(QRect(r.left() + (seed * 37) % qMax(1, r.width() - 40), r.center().y() - 20, 40, 40),
                   QColor(230, 230, 220));
    };
}

/// A dark scene in `picture`: black-ish at its top (luma about 3), a sky
/// getting lighter, and bright things only from `brightFrom` rows down.
std::function<void(QImage &, const QRect &)> darkTop(int brightFrom, int seed)
{
    return [brightFrom, seed](QImage &img, const QRect &r) {
        for (int y = r.top(); y <= r.bottom(); ++y) {
            const int row = y - r.top();
            const int v = row < brightFrom ? 3 + 25 * row / qMax(1, brightFrom) : 0;
            QRgb *line = reinterpret_cast<QRgb *>(img.scanLine(y));
            for (int x = r.left(); x <= r.right(); ++x)
                line[x] = qRgb(v / 2, v, v * 2 > 255 ? 255 : v * 2);
        }
        QPainter p(&img);
        p.fillRect(QRect(r.left(), r.top() + brightFrom, r.width(), r.height() - brightFrom),
                   QColor::fromHsv((seed * 53) % 360, 120, 170));
    };
}

FrameScan scan(const QImage &img)
{
    return scanBgr0(img.constBits(), img.width(), img.height(), int(img.bytesPerLine()));
}

QString describe(const QMargins &m)
{
    return QStringLiteral("%1,%2,%3,%4").arg(m.left()).arg(m.top()).arg(m.right()).arg(m.bottom());
}

QString describe(const QRect &r)
{
    return QStringLiteral("%1x%2+%3+%4").arg(r.width()).arg(r.height()).arg(r.x()).arg(r.y());
}

/// A 2.39:1 film in a 16:9 frame: 268 rows of picture, 46 black rows above
/// and below.
const QRect kLetterbox(0, 46, 640, 268);
/// A 4:3 show in a 16:9 frame: 480 columns, 80 black at each side.
const QRect kPillarbox(80, 0, 480, 360);

QVector<FrameScan> brightFrames(const QRect &picture, int count, int firstSeed = 1)
{
    QVector<FrameScan> frames;
    for (int i = 0; i < count; ++i)
        frames << scan(frame(k169, picture, bright(firstSeed + i)));
    return frames;
}

} // namespace

#define COMPARE_MARGINS(actual, expected)                                                               \
    QVERIFY2((actual) == (expected), qPrintable(QStringLiteral("%1, expected %2").arg(describe(actual), \
                                                                                      describe(expected))))

// The film's own bars, or the black one row short at the top or the bottom:
// next to the picture a bar's last row takes some of its colour as mpv makes
// RGB of the frame, on a Mac enough for it to count as no black. The margin
// cuts it all the same (kEdgeMargin).
static bool sameTrim(const QMargins &found, const QMargins &bars)
{
    const auto fits = [](int is, int expected) { return is == expected || (expected > 0 && is == expected - 1); };
    static_assert(kEdgeMargin >= 2);
    return found.left() == bars.left() && found.right() == bars.right() && fits(found.top(), bars.top())
           && fits(found.bottom(), bars.bottom());
}

#define COMPARE_TRIM(actual, expected)                                                                     \
    QVERIFY2(sameTrim(actual, expected), qPrintable(QStringLiteral("%1, expected %2")                      \
                                                        .arg(describe(actual), describe(expected))))

class TestBlackBars : public QObject
{
    Q_OBJECT
private slots:
    // --- 1. The rules ------------------------------------------------------

    void scanFindsTheEdges()
    {
        const FrameScan s = scan(frame(k169, kLetterbox, bright(3)));
        QCOMPARE(s.size, k169);
        QVERIFY(s.informative);
        COMPARE_MARGINS(s.black, QMargins(0, 46, 0, 46));
        COMPARE_MARGINS(s.content, QMargins(0, 46, 0, 46));

        // A black frame shows nothing; its every row is black.
        const FrameScan black = scan(frame(k169, QRect(), [](QImage &, const QRect &) {}));
        QVERIFY(!black.informative);
        COMPARE_MARGINS(black.black, QMargins(640, 360, 640, 360));
        COMPARE_MARGINS(black.content, QMargins(640, 360, 640, 360));

        // Different frames differ; the same one is the same.
        QVERIFY(scan(frame(k169, kLetterbox, bright(4))).signature != s.signature);
        QCOMPARE(scan(frame(k169, kLetterbox, bright(3))).signature, s.signature);
    }

    void letterboxIsFound()
    {
        const Decision d = decide(brightFrames(kLetterbox, 10));
        qInfo("%s", qPrintable(d.why));
        QCOMPARE(d.frameSize, k169);
        COMPARE_MARGINS(d.bars, QMargins(0, 46, 0, 46));
        COMPARE_MARGINS(d.trim, QMargins(0, 46 + kEdgeMargin, 0, 46 + kEdgeMargin));
        QCOMPARE(d.picture(), QRect(0, 48, 640, 264));
        QVERIFY(d.trims());
    }

    void pillarboxIsFound()
    {
        const Decision d = decide(brightFrames(kPillarbox, 10));
        COMPARE_MARGINS(d.bars, QMargins(80, 0, 80, 0));
        COMPARE_MARGINS(d.trim, QMargins(82, 0, 82, 0));
    }

    void barsOnAllSidesAreFound()
    {
        // A 4:3 show letterboxed into 16:9 for TV, then pillarboxed again.
        const Decision d = decide(brightFrames(QRect(100, 30, 440, 300), 8));
        COMPARE_MARGINS(d.bars, QMargins(100, 30, 100, 30));
    }

    void barsOfUnequalSizesAreFound()
    {
        // An encode that put the picture one row off the middle.
        const Decision d = decide(brightFrames(QRect(0, 45, 640, 268), 8));
        COMPARE_MARGINS(d.bars, QMargins(0, 45, 0, 47));
    }

    void aPictureFillingTheFrameIsKept()
    {
        const Decision d = decide(brightFrames(QRect(QPoint(0, 0), k169), 10));
        QVERIFY(!d.trims());
        COMPARE_MARGINS(d.bars, QMargins());
    }

    // A film whose top is dark in every frame: a night sky, black at the very
    // top. It isn't a bar: nothing bright begins where the black ends; the
    // sky gets lighter slowly, scene by scene at another height.
    void darkScenesAreKept()
    {
        QVector<FrameScan> frames;
        for (int i = 0; i < 10; ++i)
            frames << scan(frame(k169, QRect(QPoint(0, 0), k169), darkTop(60 + 17 * i, i)));
        const Decision d = decide(frames);
        qInfo("%s", qPrintable(d.why));
        QVERIFY(d.informative >= kMinInformative);
        COMPARE_MARGINS(d.trim, QMargins());
    }

    // Night shots whose top rows are not quite black: a sky with noise and
    // grain above kBlackMax, or as a whole above kBlackMean. Kept, even
    // where the bright part begins at the same row in every frame.
    void nearlyBlackSkiesAreKept()
    {
        QVector<FrameScan> grainy, dim;
        QRandomGenerator rng(7);
        for (int i = 0; i < 10; ++i) {
            QImage g = frame(k169, QRect(0, 50, 640, 310), bright(i));
            for (int y = 0; y < 50; ++y) {
                QRgb *line = reinterpret_cast<QRgb *>(g.scanLine(y));
                for (int x = 0; x < 640; ++x) {
                    const int v = int(rng.bounded(26));   // 0-25: grain up to above kBlackMax
                    line[x] = qRgb(v, v, v);
                }
            }
            grainy << scan(g);
            QImage d = frame(k169, QRect(0, 50, 640, 310), bright(i));
            QPainter(&d).fillRect(QRect(0, 0, 640, 50), QColor(9, 9, 9));   // flat, but above kBlackMean
            dim << scan(d);
        }
        const Decision g = decide(grainy);
        COMPARE_MARGINS(g.trim, QMargins());
        const Decision d = decide(dim);
        COMPARE_MARGINS(d.trim, QMargins());
    }

    // A letterboxed film with dark scenes among the bright ones: the dark
    // ones' picture begins lower, but the bars are what is black in all, and
    // the bright ones reach them.
    void darkScenesInALetterboxedFilmDontMoveTheBars()
    {
        QVector<FrameScan> frames = brightFrames(kLetterbox, 5);
        for (int i = 0; i < 5; ++i)
            frames << scan(frame(k169, kLetterbox, darkTop(40 + 20 * i, 10 + i)));
        const Decision d = decide(frames);
        COMPARE_MARGINS(d.bars, QMargins(0, 46, 0, 46));
    }

    // A dark letterboxed film where the picture reaches the top bar in fewer
    // than kMinTouching frames: not sure, so the top is kept, and with it
    // the bottom, though bright in every frame right down to its bar: bars
    // come in pairs.
    void barsTheFilmRarelyReachesAreKept()
    {
        QVector<FrameScan> frames = brightFrames(kLetterbox, kMinTouching - 1);
        for (int i = 0; i < 8; ++i)
            frames << scan(frame(k169, kLetterbox, darkTop(40 + 10 * i, 20 + i)));
        const Decision d = decide(frames);
        qInfo("%s", qPrintable(d.why));
        COMPARE_MARGINS(d.trim, QMargins());
    }

    // Black on one side only, the picture's edge right at it in every frame
    // and the picture changing: a night sky over a lit street, the camera
    // still, or a dark ground. Part of the scene, kept.
    void blackOnOneSideIsKept()
    {
        for (const QRect &picture : {QRect(0, 120, 640, 240), QRect(0, 0, 640, 250), QRect(130, 0, 510, 360)}) {
            const Decision d = decide(brightFrames(picture, 10));
            qInfo("%s", qPrintable(d.why));
            COMPARE_MARGINS(d.trim, QMargins());
        }
    }

    // Many frames of a hard-compressed clip: some have dark specks of the
    // picture in the rows of a bar that share a block with it. With
    // Rules::specksAreNoPicture they don't end the bar, unless they are in
    // half the frames, further in, or as bright as picture, however narrow.
    void specksOfAFewFramesDontEndABar()
    {
        const auto specked = [](int seed, int rows, int luma) {
            QImage img = frame(k169, kLetterbox, bright(seed));
            QPainter(&img).fillRect(QRect(200, 46 - rows, 3, rows), QColor(luma, luma, luma));
            return scan(img);
        };
        const auto trimWith = [&](int frames, int rows, int luma, const Rules &rules) {
            QVector<FrameScan> all = brightFrames(kLetterbox, 10 - frames);
            for (int i = 0; i < frames; ++i)
                all << specked(100 + i, rows, luma);
            return decide(all, rules).trim;
        };
        const QMargins bars(0, 46 + kEdgeMargin, 0, 46 + kEdgeMargin);
        const Rules specks{true, false};
        COMPARE_MARGINS(trimWith(3, 6, 30, specks), bars);
        COMPARE_MARGINS(trimWith(3, 6, 30, Rules()), QMargins());
        COMPARE_MARGINS(trimWith(5, 6, 30, specks), QMargins());
        COMPARE_MARGINS(trimWith(3, kSpill + 2, 30, specks), QMargins());
        COMPARE_MARGINS(trimWith(3, 6, 200, specks), QMargins());
        // The same picture with a dark speck and with a bright one: two
        // frames, though they differ in nothing else.
        QVector<FrameScan> same = brightFrames(kLetterbox, 8);
        same << specked(100, 6, 30) << specked(100, 6, 200);
        QCOMPARE(same.at(8).signature, same.at(9).signature);
        QCOMPARE(decide(same, specks).frames, 10);
        COMPARE_MARGINS(decide(same, specks).trim, QMargins());

        // Subtitles in the bottom bar in 4 frames of 10, the tails of two
        // letters 6 rows lower than the rest: too narrow for clear picture
        // (content), but nothing of them may be cut.
        QVector<FrameScan> subtitled = brightFrames(kLetterbox, 6);
        for (int i = 0; i < 4; ++i) {
            QImage img = frame(k169, kLetterbox, bright(50 + i));
            QPainter p(&img);
            p.fillRect(QRect(220, 325, 200, 10), Qt::white);
            p.fillRect(QRect(250, 335, 3, 6), Qt::white);
            p.fillRect(QRect(300, 335, 3, 6), Qt::white);
            p.end();
            subtitled << scan(img);
            QCOMPARE(subtitled.last().content.bottom(), 360 - 335);
        }
        QVERIFY(decide(subtitled, specks).trim.bottom() <= 360 - 341);
    }

    // One picture on a black wall, brighter and brighter: with
    // Rules::brightnessIsNoChange still one picture, however far its light
    // goes. A film's shots are other pictures, at any brightness.
    void aStillPictureInAnyLightIsKept()
    {
        const Rules light{false, true};
        QVector<FrameScan> still, film;
        for (int i = 0; i < 10; ++i) {
            const double bright = 0.4 + 0.06 * i;
            const auto stripes = [&](int shot) {
                return [&, shot](QImage &img, const QRect &r) {
                    QPainter p(&img);
                    for (int k = 0; k < 8; ++k) {
                        const int v = int(bright * (110 + 140 * ((k * 5 + shot * (k + 3)) % 8) / 8));
                        p.fillRect(QRect(r.left() + k * r.width() / 8, r.top(), r.width() / 8, r.height()), QColor(v, v, v));
                    }
                };
            };
            still << scan(frame(k169, QRect(160, 80, 320, 200), stripes(0)));
            film << scan(frame(k169, kLetterbox, stripes(i / 3)));
        }
        QVERIFY(decide(still).trims());   // as a film's keyframes: ten different pictures
        const Decision d = decide(still, light);
        qInfo("%s", qPrintable(d.why));
        COMPARE_MARGINS(d.trim, QMargins());
        COMPARE_MARGINS(decide(film, light).bars, QMargins(0, 46, 0, 46));
    }

    // A frame with picture at every edge settles it: no bar (black in every
    // frame) can be, whatever frames come later, so the look answers there.
    void aFrameWithPictureAtEveryEdgeEndsTheLook()
    {
        QVector<FrameScan> frames = brightFrames(QRect(0, 45, 640, 270), 5);   // a letterbox
        QVERIFY(barsStillPossible(frames));
        QVERIFY(decide(frames).trims());
        frames += brightFrames(QRect(0, 0, 640, 315), 1);   // reaches the top: no top bar
        QVERIFY(barsStillPossible(frames));                // the bottom may still be one
        frames += brightFrames(QRect(0, 45, 640, 315), 1);   // and the bottom
        QVERIFY(!barsStillPossible(frames));
        COMPARE_MARGINS(decide(frames).trim, QMargins());
        // So adding more letterboxed frames trims nothing either.
        frames += brightFrames(QRect(0, 45, 640, 270), 10);
        QVERIFY(!barsStillPossible(frames));
        COMPARE_MARGINS(decide(frames).trim, QMargins());
        // One frame filling all of it settles it alone.
        QVERIFY(!barsStillPossible(brightFrames(QRect(0, 0, 640, 360), 1)));
        // A black frame (a fade) settles nothing.
        QVERIFY(barsStillPossible(brightFrames(QRect(), 1)));
    }

    // Black above and below, but much more on one side: more likely a dark
    // sky and a dark ground than bars. Kept. (Nearly equal is trimmed:
    // barsOfUnequalSizesAreFound.)
    void barsOfVeryUnequalSizesAreKept()
    {
        Decision d = decide(brightFrames(QRect(0, 30, 640, 268), 10));   // 30 and 62
        qInfo("%s", qPrintable(d.why));
        COMPARE_MARGINS(d.trim, QMargins());
        d = decide(brightFrames(QRect(30, 0, 520, 360), 10));   // 30 and 90 columns
        COMPARE_MARGINS(d.trim, QMargins());
        // Within kMatchedSlack, or half, of each other: bars.
        d = decide(brightFrames(QRect(0, 40, 640, 272), 10));   // 40 and 48
        COMPARE_MARGINS(d.bars, QMargins(0, 40, 0, 48));
    }

    // A camera standing still on a scene with black all round it: a lit
    // painting on a dark wall, grain in every frame so no two are the same.
    // Black on all four sides, in pairs, the picture right at it in every
    // frame, but the same picture: kept. A letterboxed still shot likewise.
    void aStillShotIsKept()
    {
        const auto grainy = [](const QRect &picture, int seed) {
            QImage img = frame(k169, picture, [](QImage &i, const QRect &r) {
                QPainter(&i).fillRect(r, QColor(192, 128, 64));
            });
            QRandomGenerator rng{quint32(seed)};
            for (int y = 0; y < img.height(); ++y) {
                QRgb *line = reinterpret_cast<QRgb *>(img.scanLine(y));
                for (int x = 0; x < img.width(); ++x) {
                    const int n = int(rng.bounded(7)) - 3;   // grain of +-3
                    const QRgb p = line[x];
                    line[x] = qRgb(qBound(0, qRed(p) + n, 255), qBound(0, qGreen(p) + n, 255),
                                   qBound(0, qBlue(p) + n, 255));
                }
            }
            return scan(img);
        };
        for (const QRect &picture : {QRect(160, 80, 320, 200), kLetterbox, kPillarbox}) {
            QVector<FrameScan> frames;
            for (int i = 0; i < 10; ++i)
                frames << grainy(picture, i);
            const Decision d = decide(frames);
            qInfo("%s", qPrintable(d.why));
            QCOMPARE(d.frames, 10);
            COMPARE_MARGINS(d.trim, QMargins());
        }
        // Two shots only, cut back and forth (something moving in the middle
        // of each, so the frames differ): still not sure. Three are a film.
        const auto shots = [](int count) {
            QVector<FrameScan> frames;
            for (int i = 0; i < 9; ++i) {
                frames << scan(frame(k169, kLetterbox, [count, i](QImage &img, const QRect &r) {
                    QPainter p(&img);
                    p.fillRect(r, QColor::fromHsv(i % count * 120, 160, 200));
                    p.fillRect(QRect(r.left() + 40 + 50 * i, r.center().y() - 20, 40, 40), QColor(230, 230, 220));
                }));
            }
            return decide(frames);
        };
        COMPARE_MARGINS(shots(2).trim, QMargins());
        COMPARE_MARGINS(shots(3).bars, QMargins(0, 46, 0, 46));
    }

    // Fades from black: frames that are black, or so dark they are black
    // for certain, show nothing; those half-faded show their picture. Neither
    // makes the bars larger.
    void fadesFromBlackDontMoveTheBars()
    {
        QVector<FrameScan> frames;
        for (int i = 0; i < 3; ++i)
            frames << scan(frame(k169, QRect(), [](QImage &, const QRect &) {}));
        for (int level : {4, 12, 30, 60}) {
            frames << scan(frame(k169, kLetterbox, [level](QImage &img, const QRect &r) {
                QPainter(&img).fillRect(r, QColor(level / 2, level, level));
            }));
        }
        frames << brightFrames(kLetterbox, 5);
        const Decision d = decide(frames);
        COMPARE_MARGINS(d.bars, QMargins(0, 46, 0, 46));

        // A film with no bars that fades in: nothing to trim.
        QVector<FrameScan> noBars;
        for (int level : {0, 4, 12, 30, 60, 90})
            noBars << scan(frame(k169, QRect(QPoint(0, 0), k169), [level](QImage &img, const QRect &r) {
                QPainter(&img).fillRect(r, QColor(level / 2, level, level));
            }));
        noBars << brightFrames(QRect(QPoint(0, 0), k169), 4);
        COMPARE_MARGINS(decide(noBars).trim, QMargins());
    }

    // A film whose bars change: mostly 2.39:1, with scenes that fill the
    // 16:9 frame (IMAX). One such frame is enough to keep the picture whole.
    void barsThatChangeAreKept()
    {
        QVector<FrameScan> frames = brightFrames(kLetterbox, 9);
        frames << scan(frame(k169, QRect(QPoint(0, 0), k169), bright(50)));
        const Decision d = decide(frames);
        COMPARE_MARGINS(d.trim, QMargins());
    }

    // ... and scenes at 1.90:1 (thin bars of 18 rows) among the 2.39:1 ones:
    // only the thin bars are bars, and only if the picture reaches them often
    // enough.
    void barsThatChangeKeepTheirSmallestSize()
    {
        const QRect imax(0, 18, 640, 324);
        QVector<FrameScan> frames = brightFrames(kLetterbox, 6);
        frames << brightFrames(imax, kMinTouching, 30);
        Decision d = decide(frames);
        COMPARE_MARGINS(d.bars, QMargins(0, 18, 0, 18));

        frames = brightFrames(kLetterbox, 8);
        frames << brightFrames(imax, kMinTouching - 1, 30);
        d = decide(frames);
        COMPARE_MARGINS(d.trim, QMargins());
    }

    // Subtitles burnt into the bottom bar: never cut off. The bar below the
    // lowest line of text is all that may go, with no margin: the text is
    // not an edge straight across the frame.
    void subtitlesInABarStay()
    {
        QVector<FrameScan> frames;
        for (int i = 0; i < 10; ++i) {
            QImage img = frame(k169, kLetterbox, bright(i));
            if (i % 2 == 0)
                QPainter(&img).fillRect(QRect(200, 320 + i % 4, 240, 20), Qt::white);
            frames << scan(img);
        }
        const Decision d = decide(frames);
        qInfo("%s", qPrintable(d.why));
        // The lowest text ends at row 341: at most the 18 rows below it.
        QVERIFY2(d.trim.bottom() <= 360 - 342, qPrintable(describe(d.trim)));
        // The film's own edge, at the top, has its margin.
        QCOMPARE(d.bars.top(), 46);
        QCOMPARE(d.trim.top(), 46 + kEdgeMargin);

        // A line of text across most of the frame is still not straight
        // across: letters have gaps (here 35 of 8 pixels, 280 of 640).
        frames.clear();
        for (int i = 0; i < 10; ++i) {
            QImage img = frame(k169, kLetterbox, bright(i));
            QPainter p(&img);
            for (int x = 40; x < 600; x += 16)
                p.fillRect(QRect(x, 322, 8, 20), Qt::white);
            frames << scan(img);
        }
        QCOMPARE(decide(frames).trim.bottom(), 18);
    }

    // A frame whose subtitle falls between the points its signature samples
    // has the signature of the same frame without it: it still counts with
    // its own edges, and the subtitle stays. So does the top bar: the
    // picture reaches the bottom one only once (the subtitle), not for
    // certain a bar, and bars come in pairs.
    void subtitlesBetweenSamplePointsStay()
    {
        QVector<FrameScan> frames = brightFrames(kLetterbox, 9);
        QImage img = frame(k169, kLetterbox, bright(1));
        // Rows 316-330: between the sampled rows 311 and 335.
        QPainter(&img).fillRect(QRect(200, 316, 240, 15), Qt::white);
        const FrameScan withText = scan(img);
        QCOMPARE(withText.signature, frames.first().signature);   // the same, as sampled
        frames << withText;
        const Decision d = decide(frames);
        qInfo("%s", qPrintable(d.why));
        QCOMPARE(d.frames, 10);
        COMPARE_MARGINS(d.trim, QMargins());
    }

    void barsNotAtBlackLevelAreKept()
    {
        // Grey bars (luma 30): a frame painted that way, or a picture.
        QVector<FrameScan> grey;
        for (int i = 0; i < 10; ++i) {
            QImage img = frame(k169, kLetterbox, bright(i));
            QPainter p(&img);
            p.fillRect(QRect(0, 0, 640, 46), QColor(30, 30, 30));
            p.fillRect(QRect(0, 314, 640, 46), QColor(30, 30, 30));
            grey << scan(img);
        }
        COMPARE_MARGINS(decide(grey).trim, QMargins());

        // Black, but a speck of picture in every bar row of one frame.
        QVector<FrameScan> specks = brightFrames(kLetterbox, 9);
        QImage img = frame(k169, kLetterbox, bright(40));
        for (int y = 0; y < 360; ++y)
            img.setPixel(320, y, qRgb(90, 90, 90));
        specks << scan(img);
        COMPARE_MARGINS(decide(specks).trim, QMargins());
    }

    void tooFewFramesTrimNothing()
    {
        Decision d = decide(brightFrames(kLetterbox, kMinInformative - 1));
        COMPARE_MARGINS(d.trim, QMargins());
        // Black frames don't count.
        QVector<FrameScan> frames = brightFrames(kLetterbox, kMinInformative - 1);
        for (int i = 0; i < 5; ++i)
            frames << scan(frame(k169, QRect(), [](QImage &, const QRect &) {}));
        d = decide(frames);
        COMPARE_MARGINS(d.trim, QMargins());
        // Nor does the same frame again (a still picture, a keyframe seek
        // landing on a frame already looked at).
        frames.clear();
        for (int i = 0; i < 10; ++i)
            frames << scan(frame(k169, kLetterbox, bright(1)));
        d = decide(frames);
        QCOMPARE(d.frames, 1);
        COMPARE_MARGINS(d.trim, QMargins());
        QVERIFY(!decide({}).trims());
    }

    void framesOfDifferentSizesTrimNothing()
    {
        QVector<FrameScan> frames = brightFrames(kLetterbox, 8);
        frames << scan(frame(QSize(480, 360), QRect(0, 20, 480, 320), bright(99)));
        COMPARE_MARGINS(decide(frames).trim, QMargins());
    }

    void thinBarsAndHugeBarsAreKept()
    {
        // One black row: an encoder's edge, not a bar.
        COMPARE_MARGINS(decide(brightFrames(QRect(0, 1, 640, 358), 8)).trim, QMargins());
        // Bars that leave a fifth of the frame: more likely a dark film.
        COMPARE_MARGINS(decide(brightFrames(QRect(0, 144, 640, 72), 8)).trim, QMargins());
    }

    void laterFramesOnlyMakeTheTrimSmaller()
    {
        const Decision first = decide(brightFrames(kLetterbox, 8));
        QVector<FrameScan> more = brightFrames(kLetterbox, 8);
        more << brightFrames(QRect(0, 18, 640, 324), 4, 30);
        const Decision later = atMost(decide(more), first);
        COMPARE_MARGINS(later.trim, QMargins(0, 20, 0, 20));
        // Never larger, even where later frames would find more.
        const Decision none = decide(brightFrames(QRect(QPoint(0, 0), k169), 8));
        COMPARE_MARGINS(atMost(first, none).trim, QMargins());
    }

    // --- 2. Real clips, through BarProbe --------------------------------------

    // A later trim that gives back no more than the margin cut beyond the
    // bars (an encoder's uneven edge row) is left unshown; one that cuts
    // less than a bar found at first, or that gives back rows where no margin
    // was cut (subtitles burnt into a bar), or none, is shown. The numbers
    // are those seen: under Wine with 10-bit HEVC (bars 44/45, trim
    // 0,46,0,47, then 0,46,0,46), and on Linux in a clip whose top bar later
    // lost 2 rows (0,8,0,8 then 0,6,0,8).
    void laterTrimsWithinTheMarginAreLeftUnshown()
    {
        QCOMPARE(kEdgeMargin, 2);
        const auto shown = [](QMargins bars, QMargins trim) {
            Decision d;
            d.frameSize = k169;
            d.bars = bars;
            d.trim = trim;
            return d;
        };
        const Decision wine = shown(QMargins(0, 44, 0, 45), QMargins(0, 46, 0, 47));
        QVERIFY(withinEdgeMargin(QMargins(0, 46, 0, 46), wine));
        QVERIFY(withinEdgeMargin(QMargins(0, 46, 0, 45), wine));   // all of the bottom's margin
        QVERIFY(!withinEdgeMargin(QMargins(0, 46, 0, 44), wine));  // a row of the bar: picture
        const Decision letterbox = shown(QMargins(0, 46, 0, 46), QMargins(0, 48, 0, 48));
        QVERIFY(withinEdgeMargin(QMargins(0, 46, 0, 46), letterbox));   // the margin on both
        QVERIFY(withinEdgeMargin(QMargins(0, 47, 0, 48), letterbox));
        QVERIFY(withinEdgeMargin(QMargins(0, 48, 0, 48), letterbox));   // no change
        QVERIFY(withinEdgeMargin(QMargins(0, 6, 0, 8), shown(QMargins(0, 6, 0, 6), QMargins(0, 8, 0, 8))));
        QVERIFY(withinEdgeMargin(QMargins(80, 0, 81, 0), shown(QMargins(80, 0, 80, 0), QMargins(82, 0, 82, 0))));
        // More than the margin on any one side: shown.
        QVERIFY(!withinEdgeMargin(QMargins(0, 45, 0, 48), letterbox));
        QVERIFY(!withinEdgeMargin(QMargins(0, 48, 0, 45), letterbox));
        QVERIFY(!withinEdgeMargin(QMargins(79, 0, 82, 0), shown(QMargins(80, 0, 80, 0), QMargins(82, 0, 82, 0))));
        // A film whose bars change (bars_change.mp4, bars_size_change.mkv:
        // 47 rows): shown, as a smaller trim or none.
        QVERIFY(!withinEdgeMargin(QMargins(0, 1, 0, 1), letterbox));
        QVERIFY(!withinEdgeMargin(QMargins(), letterbox));
        QVERIFY(!withinEdgeMargin(QMargins(), shown(QMargins(0, 2, 0, 2), QMargins(0, 2, 0, 2))));
        // A larger trim never comes, but would not be within it.
        QVERIFY(!withinEdgeMargin(QMargins(0, 49, 0, 48), letterbox));

        // Subtitles burnt into the bottom bar: no margin is cut there, so
        // text that later reaches 2 rows lower is shown; the top's film
        // edge keeps its margin.
        QVector<FrameScan> frames;
        for (int i = 0; i < 10; ++i) {
            QImage img = frame(k169, kLetterbox, bright(i));
            if (i % 2 == 0)
                QPainter(&img).fillRect(QRect(200, 320 + i % 4, 240, 20), Qt::white);
            frames << scan(img);
        }
        const Decision first = decide(frames);
        QCOMPARE(first.trim.top(), 46 + kEdgeMargin);
        QCOMPARE(first.trim.bottom(), first.bars.bottom());   // no margin under the text
        QVERIFY2(first.trim.bottom() > 2, qPrintable(describe(first.trim)));
        QImage lower = frame(k169, kLetterbox, bright(11));
        QPainter(&lower).fillRect(QRect(200, 322, 240, 22), Qt::white);   // ends 2 rows lower
        frames << scan(lower);
        const Decision later = atMost(decide(frames), first);
        qInfo("subtitles: trim %s at first, %s later", qPrintable(describe(first.trim)),
              qPrintable(describe(later.trim)));
        QCOMPARE(later.trim.bottom(), first.trim.bottom() - 2);
        QCOMPARE(later.trim.top(), first.trim.top());
        QVERIFY(!withinEdgeMargin(later.trim, first));
    }

    void probeFindsTheBarsInRealFiles_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<QMargins>("bars");
        QTest::newRow("letterbox") << "bars_letterbox.mp4" << QMargins(0, 46, 0, 46);
        QTest::newRow("pillarbox") << "bars_pillarbox.mp4" << QMargins(80, 0, 80, 0);
        QTest::newRow("letterbox, fading in from black") << "bars_fade_in.mp4" << QMargins(0, 46, 0, 46);
        QTest::newRow("no bars, fading in from black") << "bars_none_fade_in.mp4" << QMargins();
        QTest::newRow("dark scene, no bars") << "bars_dark_scene.mp4" << QMargins();
        QTest::newRow("solid colour, one keyframe") << "color_160x90.mp4" << QMargins();
        // Frames as stored, in their own pixels: the bars above and below
        // whether the file says to turn the picture or to show its pixels
        // wider or taller (mpv 0.41 took the stretched picture: no trim).
        QTest::newRow("letterbox, turned 90 degrees") << "bars_letterbox_rotated90.mp4" << QMargins(0, 46, 0, 46);
        QTest::newRow("letterbox, wide pixels") << "bars_letterbox_widepixels.mp4" << QMargins(0, 46, 0, 46);
        QTest::newRow("letterbox, tall pixels") << "bars_letterbox_tallpixels.mp4" << QMargins(0, 46, 0, 46);
        // Shots from a camera that stands still, with black in the scene
        // where a bar could be: black above only (a night sky; the sky over
        // a logo), or all round the same picture in every frame (a painting
        // on a black wall, with grain). An earlier version trimmed them.
        QTest::newRow("night view from a still camera, no bars") << "bars_none_night_still.mp4" << QMargins();
        QTest::newRow("dark shot with a logo, no bars") << "bars_none_dark_logo.mp4" << QMargins();
        QTest::newRow("painting on a black wall, no bars") << "bars_none_still_painting.mp4" << QMargins();
    }

    void probeFindsTheBarsInRealFiles()
    {
        QFETCH(QString, file);
        QFETCH(QMargins, bars);
        const QSize size = file.startsWith(QLatin1String("color_")) ? QSize(160, 90) : k169;
        BarProbe probe;
        probe.setSecondRoundPause(10);
        QSignalSpy decided(&probe, &BarProbe::decided);
        QSignalSpy finished(&probe, &BarProbe::finished);
        QElapsedTimer clock;
        clock.start();
        probe.start(media(file.toUtf8().constData()), size);
        QTRY_COMPARE_WITH_TIMEOUT(decided.count(), 1, 10000);
        const qint64 ms = clock.elapsed();
        const Decision d = probe.decision();
        qInfo("%s: %lld ms, %d frames: trim %s (%s)", qPrintable(file), static_cast<long long>(ms),
              probe.framesScanned(), qPrintable(describe(d.trim)), qPrintable(d.why));
        QVERIFY2(ms < BarProbe::kFirstRoundLongestMs + 1000, "the first round in good time");
        // A bar is found to the row; an encoder's darker edge row may make it
        // one row smaller, but never larger (never into the picture).
        for (int side = 0; side < 4; ++side) {
            const int want = side == 0 ? bars.left() : side == 1 ? bars.top() : side == 2 ? bars.right() : bars.bottom();
            const int got = side == 0 ? d.bars.left() : side == 1 ? d.bars.top() : side == 2 ? d.bars.right() : d.bars.bottom();
            QVERIFY2(got <= want && got >= want - 1,
                     qPrintable(QStringLiteral("bars %1, expected %2").arg(describe(d.bars), describe(bars))));
        }
        QCOMPARE(d.trims(), !bars.isNull());
        if (d.trims()) {
            // Not a row of black left inside the trim's edges, and at most
            // kEdgeMargin + 1 rows of picture cut.
            QVERIFY(d.trim.top() >= bars.top() && d.trim.top() <= bars.top() + kEdgeMargin);
            QVERIFY(d.trim.left() >= bars.left() && d.trim.left() <= bars.left() + kEdgeMargin);
        }
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 20000);
        QVERIFY(!probe.isRunning());
        // Later frames agree.
        QCOMPARE(probe.decision().trim, d.trim);
    }

    // The bars of bars_change.mp4 go for 0.3 s, between two places of the
    // first round: it trims; the second round finds the frames that fill
    // the frame, and takes the trim off.
    void probeTakesTheTrimOffWhenTheBarsGo()
    {
        BarProbe probe;
        probe.setSecondRoundPause(10);
        QSignalSpy decided(&probe, &BarProbe::decided);
        QSignalSpy revised(&probe, &BarProbe::revised);
        QSignalSpy finished(&probe, &BarProbe::finished);
        probe.start(media("bars_change.mp4"), k169);
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 20000);
        QCOMPARE(decided.count(), 1);
        qInfo("first round: trim %s; %d revision(s); in the end %s",
              qPrintable(describe(decided.first().first().value<Decision>().trim)), int(revised.count()),
              qPrintable(describe(probe.decision().trim)));
        QVERIFY(decided.first().first().value<Decision>().trims());
        QCOMPARE(revised.count(), 1);
        QCOMPARE(probe.decision().trim, QMargins());
    }

    // Clips of 40 frames with one keyframe, or five: the ten places of the first
    // round show the same few pictures again and again, which say nothing
    // for certain. The closer look at the frames between them does.
    void probeLooksCloserAtAShortClip_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<QMargins>("first");
        QTest::addColumn<QMargins>("last");
        const QMargins none, bars(0, 22 + kEdgeMargin, 0, 22 + kEdgeMargin);
        QTest::newRow("letterbox, one keyframe") << "bars_short.mp4" << bars << bars;
        // Not one frame of the clip may show picture in a bar.
        QTest::newRow("0.3 s fill the top, one keyframe") << "bars_short_change.mp4" << none << none;
        // At one frame a second, each frame counts, also those that no other
        // is made from. One of them fills the frame in the second clip, whose
        // file says that it has 25 a second.
        QTest::newRow("letterbox, one frame a second") << "bars_short_slow.mp4" << bars << bars;
        QTest::newRow("one frame of 1 s fills the frame, rate right") << "bars_short_change_slow.mp4" << none << none;
        QTest::newRow("one frame of 1 s fills the frame") << "bars_short_change_says_25.mkv" << none << none;
        // Time jumps back in the middle; the 0.3 s come after that.
        QTest::newRow("0.3 s fill the top, joined end to end") << "bars_short_change_joined.ts" << none << none;
        // Here the keyframes are enough for a trim, and none shows the 0.3 s.
        QTest::newRow("0.3 s fill the frame, five keyframes")
            << "bars_short_change_5_keyframes.mp4" << bars << none;
        // Brighter, then darker again, but one picture, on a black wall.
        QTest::newRow("a still picture fading in and out, no bars") << "bars_none_short_fade.mp4" << none << none;
    }

    void probeLooksCloserAtAShortClip()
    {
        QFETCH(QString, file);
        QFETCH(QMargins, first);
        QFETCH(QMargins, last);
        BarProbe probe;
        probe.setSecondRoundPause(10);
        QSignalSpy decided(&probe, &BarProbe::decided);
        QSignalSpy revised(&probe, &BarProbe::revised);
        QSignalSpy finished(&probe, &BarProbe::finished);
        probe.start(media(file.toUtf8().constData()), QSize(320, 180));
        // (In an event loop: QTRY_ sleeps 10 ms at each of the many steps.)
        QVERIFY(finished.wait(20000));
        QCOMPARE(decided.count(), 1);
        const Decision d = decided.first().first().value<Decision>();
        qInfo("%s", qPrintable(d.why));
        COMPARE_TRIM(d.trim, first);
        COMPARE_TRIM(probe.decision().trim, last);
        QCOMPARE(revised.count(), first == last ? 0 : 1);
    }

    // (Linux only, as SlowDrive.h is. Left out elsewhere rather than skipped:
    // scripts/wine/check-wine.py lets none of these tests skip.)
#ifdef Q_OS_LINUX
    // The drive can't keep up: the look has scanned a third of the clip
    // when it has to wait for the rest, for a quarter of a second.
    void probeLooksAtAllOfAClipOnASlowDrive()
    {
        QVERIFY2(slowdrive::available(), "the stand-in for a slow drive doesn't work in this build");
        const QString path = media("bars_short.mp4");
        BarProbe probe;
        QSignalSpy finished(&probe, &BarProbe::finished);
        probe.start(path, QSize(320, 180));
        QVERIFY(finished.wait(20000));
        const int allFrames = probe.framesScanned();

        const slowdrive::Scope scope;
        slowdrive::stallReads(path, 4000, 250);
        probe.start(path, QSize(320, 180));
        QVERIFY(finished.wait(20000));
        QVERIFY(slowdrive::readsStalled() >= 2);   // as it opened, and in the closer look
        QCOMPARE(probe.framesScanned(), allFrames);
        COMPARE_MARGINS(probe.decision().trim, QMargins(0, 22 + kEdgeMargin, 0, 22 + kEdgeMargin));

        // If mpv does pause for the drive, it goes on by itself, past frames
        // that nobody looked at: the look notices, and leaves the bars. (On
        // a very busy computer the data may be there before it is missed.)
        probe.setPausesForTheDriveForTests(true);
        probe.start(path, QSize(320, 180));
        QVERIFY(finished.wait(20000));
        qInfo("%d of %d frames, %s", probe.framesScanned(), allFrames, qPrintable(probe.decision().why));
        QCOMPARE(probe.decision().trims(), probe.framesScanned() == allFrames);
    }
#endif

    // A clip that is still being downloaded, or that a disk error cuts short:
    // it ends early for mpv, and what is to come may fill the frame, as here.
    void probeTrimsNoClipThatBreaksOff()
    {
        QFile whole(media("bars_short_change.mp4"));
        QVERIFY(whole.open(QIODevice::ReadOnly));
        const QByteArray data = whole.readAll();
        QTemporaryDir dir;
        QFile part(dir.filePath(QStringLiteral("part.mp4")));
        QVERIFY(part.open(QIODevice::WriteOnly));
        QCOMPARE(part.write(data.left(data.size() * 6 / 10)), data.size() * 6 / 10);
        part.close();
        BarProbe probe;
        QSignalSpy finished(&probe, &BarProbe::finished);
        probe.start(part.fileName(), QSize(320, 180));
        QVERIFY(finished.wait(20000));
        qInfo("%d frames, %s", probe.framesScanned(), qPrintable(probe.decision().why));
        QVERIFY(probe.framesScanned() > BarProbe::kFirstRound + 10);   // it did look closer
        QVERIFY2(!probe.decision().trims(), qPrintable(describe(probe.decision().trim)));
    }

    // Another file in the middle of a closer look (Fit pressed, then Next):
    // the one answer that comes is the new file's.
    void probeStartedAgainInACloserLook()
    {
        BarProbe probe;
        QSignalSpy decided(&probe, &BarProbe::decided);
        QSignalSpy finished(&probe, &BarProbe::finished);
        probe.start(media("bars_short_change.mp4"), QSize(320, 180));
        QTRY_VERIFY_WITH_TIMEOUT(probe.framesScanned() > BarProbe::kFirstRound + 2, 10000);
        QCOMPARE(decided.count(), 0);
        probe.start(media("bars_short.mp4"), QSize(320, 180));
        QVERIFY(finished.wait(20000));
        QCOMPARE(decided.count(), 1);
        COMPARE_TRIM(probe.decision().trim, QMargins(0, 22 + kEdgeMargin, 0, 22 + kEdgeMargin));
    }

    // bars_size_change.mkv's frames are 480x360 for 0.3 s, between two
    // places of the first round: it trims; the second round meets those
    // frames, whose pixels the trim doesn't fit, and takes it off.
    void probeTakesTheTrimOffWhenTheFramesChangeSize()
    {
        BarProbe probe;
        probe.setSecondRoundPause(10);
        QSignalSpy decided(&probe, &BarProbe::decided);
        QSignalSpy revised(&probe, &BarProbe::revised);
        QSignalSpy finished(&probe, &BarProbe::finished);
        probe.start(media("bars_size_change.mkv"), k169);
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 20000);
        QCOMPARE(decided.count(), 1);
        QVERIFY(decided.first().first().value<Decision>().trims());
        QCOMPARE(revised.count(), 1);
        QCOMPARE(probe.decision().trim, QMargins());
    }

    void probeOfAFileThatIsNotThere()
    {
        BarProbe probe;
        QSignalSpy decided(&probe, &BarProbe::decided);
        probe.start(media("no_such_file.mp4"), k169);
        QTRY_COMPARE_WITH_TIMEOUT(decided.count(), 1, 10000);
        QVERIFY(!probe.decision().trims());
        QTRY_VERIFY(!probe.isRunning());
    }

    void probeFramesOfAnotherSizeTrimNothing()
    {
        BarProbe probe;
        QSignalSpy decided(&probe, &BarProbe::decided);
        probe.start(media("bars_letterbox.mp4"), QSize(320, 180));
        QTRY_COMPARE_WITH_TIMEOUT(decided.count(), 1, 10000);
        QVERIFY(!probe.decision().trims());
    }

    // --- 3. With the player ---------------------------------------------------

    // Paused here and in the tests below that read the trimmed size: with
    // no picture shown (a headless player), the newer mpv of the Windows
    // build at times holds the new size back while it plays (seen under
    // Wine: no report in 20 s); paused, mpv redraws at once. Fit while
    // playing, with a picture, is tst_window_size's fitTrimsBarsInThePicture.
    void trimShowsThePictureAndEndsWithTheFile()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        player.setMpvProperty(QStringLiteral("loop-file"), QStringLiteral("inf"));
        PictureTrim trim(&player);
        player.load(media("bars_letterbox.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled() && player.videoSize().isValid(), 10000);
        player.pause();
        QCOMPARE(player.videoSize(), k169);   // as stored: opening trims nothing
        QCOMPARE(player.videoFrameSize(), k169);
        QCOMPARE(player.videoCrop(), QRect(QPoint(0, 0), k169));

        QSignalSpy ready(&trim, &PictureTrim::ready);
        QVERIFY(!trim.prepare());   // looks first
        QVERIFY(trim.isPreparing());
        QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 10000);
        QVERIFY(!trim.isPreparing());
        // mpv shows the picture less its bars and kEdgeMargin rows each side
        // (the clip's encoder leaves a dim row at each edge of the bars, so
        // they may be found one row smaller).
        const QMargins t = trim.trim();
        qInfo("letterbox trim %s", qPrintable(describe(t)));
        QVERIFY2(t.left() == 0 && t.right() == 0, qPrintable(describe(t)));
        QVERIFY2(t.top() >= 45 + kEdgeMargin && t.top() <= 46 + kEdgeMargin, qPrintable(describe(t)));
        QVERIFY2(t.bottom() >= 45 + kEdgeMargin && t.bottom() <= 46 + kEdgeMargin, qPrintable(describe(t)));
        QCOMPARE(player.videoSize(), QSize(640, 360 - t.top() - t.bottom()));
        QCOMPARE(player.videoCrop(), QRect(0, t.top(), 640, 360 - t.top() - t.bottom()));
        QCOMPARE(player.videoSourceHeight(), 360);
        QVERIFY(player.isPictureTrimmed());
        // A second press: known, ready at once.
        QVERIFY(trim.prepare());

        // The next file starts as stored.
        player.load(media("bars_pillarbox.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled() && player.videoSize().isValid(), 10000);
        player.pause();
        QCOMPARE(player.videoSize(), k169);
        QVERIFY(!player.isPictureTrimmed());
        COMPARE_MARGINS(trim.trim(), QMargins());
        QVERIFY(!trim.prepare());
        QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 2, 10000);
        const QMargins p = trim.trim();
        qInfo("pillarbox trim %s", qPrintable(describe(p)));
        QVERIFY2(p.top() == 0 && p.bottom() == 0, qPrintable(describe(p)));
        QVERIFY2(p.left() >= 79 + kEdgeMargin && p.left() <= 80 + kEdgeMargin, qPrintable(describe(p)));
        QVERIFY2(p.right() >= 79 + kEdgeMargin && p.right() <= 80 + kEdgeMargin, qPrintable(describe(p)));
        QCOMPARE(player.videoSize(), QSize(640 - p.left() - p.right(), 360));

        // The same file again starts as stored too.
        player.load(media("bars_pillarbox.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled() && player.videoSize() == k169, 10000);
        QVERIFY(!player.isPictureTrimmed());
    }

    // A trim belongs to one film: whatever is done with the flat VR view (V)
    // before the next file starts, that file shows whole. (A trim set for all
    // files came back as the view's own video-crop ended with its file: mpv
    // put back what it had found, and every later film was cut.)
    void trimNeverReachesAnotherFilm()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        player.setMpvProperty(QStringLiteral("loop-file"), QStringLiteral("inf"));
        player.pause();
        const QRect pillarbox(81, 0, 477, 360);
        const struct {
            const char *name;
            QByteArray keys;   // F: trimmed, as Fit does; V: the view on or off; ".": mpv shows it before going on
        } orders[] = {
            {"Fit, V, V, next", "F.V.V."},
            {"Fit, V, next at once", "F.V"},
            {"V, V, Fit, V, V, Fit, next", "V.V.F.V.V.F."},
        };
        for (const auto &order : orders) {
            player.load(media("bars_pillarbox.mp4"));
            QTRY_VERIFY2_WITH_TIMEOUT(player.isVideoSizeSettled() && player.videoSize() == k169, order.name, 10000);
            QSize shown = k169;
            for (const char key : order.keys) {
                if (key == 'F') {
                    QVERIFY2(player.setPictureTrim(pillarbox), order.name);
                    shown = pillarbox.size();
                } else if (key == 'V') {
                    const bool on = !player.isVrViewOn();
                    QVERIFY2(player.setVrView(on), order.name);
                    QVERIFY2(!player.isPictureTrimmed(), order.name);
                    shown = on ? vrview::flatSize(player.vrLayout(), k169) : k169;
                } else {
                    QTRY_VERIFY2_WITH_TIMEOUT(player.videoSize() == shown, order.name, 10000);
                }
            }
            player.load(media("bars_letterbox.mp4"));
            QTRY_VERIFY2_WITH_TIMEOUT(player.isVideoSizeSettled() && player.videoSize().isValid(), order.name, 10000);
            const QString crop = player.getMpvProperty(QStringLiteral("video-crop")).toString();
            QVERIFY2(crop.isEmpty() && player.videoSize() == k169 && player.videoCrop() == QRect(QPoint(0, 0), k169),
                     qPrintable(QStringLiteral("%1: the next film is cut to %2 (video-crop \"%3\")")
                                    .arg(QLatin1String(order.name), describe(player.videoCrop()), crop)));
        }
    }

    // Stopped while the second round still looks: it stops too (nothing
    // more read of the file), and the picture's trim ends with it.
    void lookEndsWhenPlaybackStops()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        player.setMpvProperty(QStringLiteral("loop-file"), QStringLiteral("inf"));
        PictureTrim trim(&player);
        player.load(media("bars_letterbox.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled() && player.videoSize().isValid(), 10000);
        QSignalSpy ready(&trim, &PictureTrim::ready);
        QSignalSpy changed(&trim, &PictureTrim::trimChanged);
        QVERIFY(!trim.prepare());
        QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 10000);
        QVERIFY(player.isPictureTrimmed());
        QVERIFY(trim.isStillLooking());   // 30 more frames, 150 ms apart
        player.stop();
        QTRY_VERIFY_WITH_TIMEOUT(!trim.isStillLooking(), 2000);
        QVERIFY(!player.isPictureTrimmed());
        QTest::qWait(300);
        QCOMPARE(changed.count(), 0);
        QVERIFY(!player.isPictureTrimmed());
    }

    void trimIsDroppedWhenAnotherFileStarts()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        PictureTrim trim(&player);
        player.load(media("bars_letterbox.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled() && player.videoSize().isValid(), 10000);
        QSignalSpy ready(&trim, &PictureTrim::ready);
        QSignalSpy dropped(&trim, &PictureTrim::dropped);
        QVERIFY(!trim.prepare());
        player.load(media("bars_pillarbox.mp4"));   // before the look has answered
        QTRY_COMPARE_WITH_TIMEOUT(dropped.count(), 1, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled() && player.videoSize().isValid(), 10000);
        QTest::qWait(300);
        QCOMPARE(ready.count(), 0);
        QCOMPARE(player.videoSize(), k169);   // nothing trimmed
        QVERIFY(!player.isPictureTrimmed());
    }

    void trimOfADarkSceneIsNone()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        PictureTrim trim(&player);
        player.load(media("bars_dark_scene.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled() && player.videoSize().isValid(), 10000);
        QSignalSpy ready(&trim, &PictureTrim::ready);
        QVERIFY(!trim.prepare());
        QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 10000);
        QCOMPARE(player.videoSize(), k169);
        QVERIFY(!player.isPictureTrimmed());
        QVERIFY(trim.prepare());   // known: no look again
    }

    // The file's frames change size while trimmed: the trim comes off (here
    // as the player shows the other frames, paused there, before the
    // look's second round gets to them, or by that round: either way).
    void trimComesOffWhenTheFramesChangeSize()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        PictureTrim trim(&player);
        player.load(media("bars_size_change.mkv"));
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled() && player.videoSize().isValid(), 10000);
        player.pause();
        QSignalSpy ready(&trim, &PictureTrim::ready);
        QSignalSpy changed(&trim, &PictureTrim::trimChanged);
        QVERIFY(!trim.prepare());
        QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 10000);
        QVERIFY(player.isPictureTrimmed());
        player.seek(3.0);   // inside the 480x360 frames
        QTRY_COMPARE_WITH_TIMEOUT(player.videoFrameSize(), QSize(480, 360), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isPictureTrimmed(), 3000);
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(480, 360), 3000);
        QCOMPARE(changed.count(), 1);
        COMPARE_MARGINS(trim.trim(), QMargins());
        QVERIFY(trim.prepare());   // known: no trim, and no new look
    }

    // A file with a crop of its own (Matroska's PixelCrop) shows as that
    // crop has it: no look, no trim, though its picture has bars.
    void trimOfAFileThatCropsItselfIsNone()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        PictureTrim trim(&player);
        player.load(media("bars_letterbox_pixelcrop.mkv"));
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled() && player.videoSize().isValid(), 10000);
        // mpv crops the stored frames itself (its PixelCrop), or the player
        // has the frames cut to the crop as the file opens, with a
        // video-crop of all of the cut frame set for the file.
        const auto croppedAsTheFileSays = [&player] {
            return player.videoSize() == QSize(640, 340)
                   && (player.videoCrop() == QRect(0, 10, 640, 340)
                       || (player.videoFrameSize() == QSize(640, 340) && player.videoCrop() == QRect(0, 0, 640, 340)
                           && player.isVideoCropSetForFile()));
        };
        QVERIFY2(croppedAsTheFileSays(), qPrintable(describe(player.videoCrop())));
        QVERIFY(trim.prepare());   // ready at once
        QVERIFY(!trim.isPreparing());
        QVERIFY(!trim.isStillLooking());
        QTest::qWait(200);
        QVERIFY2(croppedAsTheFileSays(), qPrintable(describe(player.videoCrop())));
        QVERIFY(!player.isPictureTrimmed());
    }

    // A crop set for the file as it opened, as the player sets one that a
    // file's container names (mpv's file-local video-crop, here the whole
    // frame, as after a filter that cut it): the trim neither looks nor
    // replaces it, and taking a trim off leaves it. The next file, with no
    // such crop, is trimmed as usual, and its trim is the trim's own.
    void trimLeavesACropSetForTheFile()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        player.setMpvProperty(QStringLiteral("loop-file"), QStringLiteral("inf"));
        PictureTrim trim(&player);
        player.load(media("bars_letterbox.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled() && player.videoSize().isValid(), 10000);
        QVERIFY(!player.isVideoCropSetForFile());
        const QString fileCrop = QStringLiteral("640x360+0+0");
        player.setMpvProperty(QStringLiteral("file-local-options/video-crop"), fileCrop);
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoCropSetForFile(), 5000);

        QVERIFY(trim.prepare());   // ready at once: no look
        QVERIFY(!trim.isPreparing());
        COMPARE_MARGINS(trim.trim(), QMargins());
        QVERIFY(!player.setPictureTrim(QRect(0, 47, 640, 266)));
        QVERIFY(!player.isPictureTrimmed());
        QVERIFY(player.setPictureTrim(QRect()));
        QTest::qWait(200);
        QCOMPARE(player.getMpvProperty(QStringLiteral("video-crop")).toString(), fileCrop);
        QCOMPARE(player.videoSize(), k169);

        // The next file: mpv puts video-crop back as it was before the last.
        player.load(media("bars_letterbox.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled() && player.videoSize().isValid(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!player.isVideoCropSetForFile(), 5000);
        player.pause();
        QSignalSpy ready(&trim, &PictureTrim::ready);
        QVERIFY(!trim.prepare());
        QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 10000);
        QVERIFY(player.isPictureTrimmed());
        const QMargins t = trim.trim();
        QVERIFY2(t.top() > 0 && t.bottom() > 0, qPrintable(describe(t)));
        QCOMPARE(player.videoSize(), QSize(640, 360 - t.top() - t.bottom()));
        // mpv says the trim back as the player set it: it is the trim's
        // own, not a crop set for the file.
        QCOMPARE(player.getMpvProperty(QStringLiteral("video-crop")).toString(),
                 QStringLiteral("640x%1+0+%2").arg(360 - t.top() - t.bottom()).arg(t.top()));
        QTest::qWait(200);
        QVERIFY(!player.isVideoCropSetForFile());
    }

    // The trim of bars_change.mp4 that the first round makes is taken off
    // when a later frame shows picture where the bars were.
    void trimComesOffWhenTheBarsGo()
    {
        MpvPlayer player(MpvPlayer::Mode::Headless);
        player.setMpvProperty(QStringLiteral("loop-file"), QStringLiteral("inf"));
        PictureTrim trim(&player);
        player.load(media("bars_change.mp4"));
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled() && player.videoSize().isValid(), 10000);
        player.pause();
        QSignalSpy ready(&trim, &PictureTrim::ready);
        QVERIFY(!trim.prepare());
        QSignalSpy changed(&trim, &PictureTrim::trimChanged);
        QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 10000);
        QVERIFY(player.isPictureTrimmed());
        QVERIFY(player.videoSize().height() < 360);
        QTRY_VERIFY_WITH_TIMEOUT(!trim.isStillLooking(), 20000);
        QCOMPARE(changed.count(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), k169, 5000);
        COMPARE_MARGINS(trim.trim(), QMargins());
        QVERIFY(!player.isPictureTrimmed());
    }

    // 10-bit HEVC whose picture reaches 2 rows further into the top bar and
    // 1 into the bottom one for 0.3 s that only the second round sees (an
    // edge the encoder leaves uneven): the trim the first round made stays,
    // and the picture keeps its size. With 3 rows more at the top
    // (bars_edge_far_hevc10.mkv), more than the margin, the change is shown
    // as usual: here the trim comes off, since the top's black then ends 4
    // rows above where the picture begins in most frames, too far for an
    // edge the picture reaches (kEdgeTolerance), and a bar at the bottom
    // alone is no pair.
    void trimStaysWhenALaterFrameReachesOnlyTheMargin_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<bool>("shown");
        QTest::newRow("2 and 1 rows more: unshown") << "bars_edge_hevc10.mkv" << false;
        QTest::newRow("3 rows more at the top: shown") << "bars_edge_far_hevc10.mkv" << true;
    }

    void trimStaysWhenALaterFrameReachesOnlyTheMargin()
    {
        QFETCH(QString, file);
        QFETCH(bool, shown);
        MpvPlayer player(MpvPlayer::Mode::Headless);
        player.setMpvProperty(QStringLiteral("loop-file"), QStringLiteral("inf"));
        PictureTrim trim(&player);
        player.load(media(qPrintable(file)));
        QTRY_VERIFY_WITH_TIMEOUT(player.isVideoSizeSettled() && player.videoSize().isValid(), 10000);
        player.pause();
        QSignalSpy ready(&trim, &PictureTrim::ready);
        QVERIFY(!trim.prepare());
        QSignalSpy changed(&trim, &PictureTrim::trimChanged);
        QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 10000);
        QVERIFY(player.isPictureTrimmed());
        const QMargins first = trim.trim();
        const QSize picture = player.videoSize();
        QVERIFY2(first.top() >= 45 + kEdgeMargin && first.bottom() >= 45 + kEdgeMargin, qPrintable(describe(first)));
        QCOMPARE(picture, QSize(640, 360 - first.top() - first.bottom()));
        QTRY_VERIFY_WITH_TIMEOUT(!trim.isStillLooking(), 20000);
        const QMargins later = trim.decision().trim;
        qInfo("%s: trim %s at first, the look found %s later, %s in force", qPrintable(file),
              qPrintable(describe(first)), qPrintable(describe(later)), qPrintable(describe(trim.trim())));
        if (!shown) {
            // The second round did find the uneven edge, within the margin.
            QVERIFY2(later != first, qPrintable(describe(later)));
            QVERIFY2(later.top() >= first.top() - kEdgeMargin && later.bottom() >= first.bottom() - kEdgeMargin,
                     qPrintable(describe(later)));
            QTest::qWait(300);
            QCOMPARE(changed.count(), 0);
            COMPARE_MARGINS(trim.trim(), first);
            QCOMPARE(player.videoSize(), picture);
        } else {
            QVERIFY2(later.top() < first.top() - kEdgeMargin, qPrintable(describe(later)));
            QCOMPARE(changed.count(), 1);
            COMPARE_MARGINS(trim.trim(), later);
            QTRY_COMPARE_WITH_TIMEOUT(player.videoSize(), QSize(640, 360 - later.top() - later.bottom()), 5000);
            QCOMPARE(player.isPictureTrimmed(), !later.isNull());
            return;
        }
        QVERIFY(player.isPictureTrimmed());
    }
};


QTEST_MAIN(TestBlackBars)
#include "tst_black_bars.moc"
