#include "AutoZoom.h"
#include "ExportPresets.h"

#include <QtTest>

using namespace AutoZoom;

class AutoZoomTests : public QObject
{
    Q_OBJECT

private slots:
    void sidecarPathReplacesTheExtension()
    {
        QCOMPARE(sidecarPath(QStringLiteral("/videos/2026-12-06_10-00-00.000.webm")),
                 QStringLiteral("/videos/2026-12-06_10-00-00.000.clicks.json"));
        QCOMPARE(sidecarPath(QStringLiteral("/videos/plain")), QStringLiteral("/videos/plain.clicks.json"));
    }

    void parseClickLogMapsTheAreaToVideoPixels()
    {
        const QByteArray json = R"({
            "version": 1, "source": "kwin", "capture": "region",
            "area": {"x": 100, "y": 50, "width": 800, "height": 600},
            "events": [
                {"t": 2.5, "kind": "press", "button": "left", "x": 500, "y": 350},
                {"t": 1.0, "kind": "press", "button": "left", "x": 100, "y": 50},
                {"t": 1.5, "kind": "move", "x": 300, "y": 300},
                {"t": 3.0, "kind": "press", "button": "left", "x": 2000, "y": 300}
            ]
        })";
        const ClickLog log = parseClickLog(json, 1600, 1200);
        QVERIFY(log.valid);
        QCOMPARE(log.source, QStringLiteral("kwin"));
        QCOMPARE(log.clicks.size(), 2);
        QCOMPARE(log.clicks.at(0).seconds, 1.0);
        QCOMPARE(log.clicks.at(0).x, 0.0);
        QCOMPARE(log.clicks.at(1).x, 800.0);
        QCOMPARE(log.clicks.at(1).y, 600.0);

        QVERIFY(!parseClickLog("not json", 1600, 1200).valid);
        QVERIFY(!parseClickLog(json, 0, 0).valid);
        QVERIFY(!parseClickLog(R"({"area": {"width": 0, "height": 10}, "events": []})", 10, 10).valid);
    }

    void easingIsSmoothAndClamped()
    {
        QCOMPARE(easing(-1.0), 0.0);
        QCOMPARE(easing(0.0), 0.0);
        QVERIFY(qAbs(easing(0.5) - 0.5) < 1e-9);
        QCOMPARE(easing(1.0), 1.0);
        QCOMPARE(easing(2.0), 1.0);
        QVERIFY(easing(0.1) < 0.1);
        QVERIFY(easing(0.9) > 0.9);
    }

    void nearbyClicksShareOneKeyframe()
    {
        const QList<Click> clicks{
            {3.0, 1000.0, 500.0},
            {4.0, 1100.0, 560.0},
            {5.5, 1050.0, 520.0},
            {12.0, 200.0, 900.0},
        };
        const QList<Keyframe> keyframes = keyframesFromClicks(clicks, 1920, 1080, 2.0);
        QCOMPARE(keyframes.size(), 2);
        QCOMPARE(keyframes.at(0).startSeconds, 3.0 - kEaseSeconds);
        QCOMPARE(keyframes.at(0).endSeconds, 5.5 + kHoldSeconds);
        QCOMPARE(keyframes.at(0).x, 1050.0);
        QCOMPARE(keyframes.at(0).y, 530.0);
        QCOMPARE(keyframes.at(0).zoom, 2.0);
        QCOMPARE(keyframes.at(1).startSeconds, 12.0 - kEaseSeconds);
        QCOMPARE(keyframes.at(1).x, 200.0);
    }

    void distantClicksStartANewKeyframe()
    {
        const QList<Click> clicks{
            {1.0, 100.0, 100.0},
            {2.0, 1800.0, 100.0},
        };
        const QList<Keyframe> keyframes = keyframesFromClicks(clicks, 1920, 1080, 2.0);
        QCOMPARE(keyframes.size(), 2);
        QVERIFY(keyframes.at(1).startSeconds >= keyframes.at(0).endSeconds + kEaseSeconds - 1e-9);
        QCOMPARE(keyframes.at(0).startSeconds, 0.5);
        QCOMPARE(keyframes.at(0).endSeconds, 1.0);
    }

    void normalizingSortsClampsAndSeparates()
    {
        QList<Keyframe> keyframes{
            {10.0, 9.0, 5000.0, -20.0, 9.0},
            {2.0, 6.0, 100.0, 100.0, 1.0},
            {3.0, 4.0, 100.0, 100.0, 2.0},
        };
        const QList<Keyframe> normalized = normalizedKeyframes(keyframes, 1920, 1080);
        QCOMPARE(normalized.size(), 3);
        QCOMPARE(normalized.at(0).startSeconds, 2.0);
        QCOMPARE(normalized.at(0).zoom, kMinimumZoom);
        QCOMPARE(normalized.at(0).endSeconds, 2.5);
        QCOMPARE(normalized.at(1).startSeconds, 3.0);
        QCOMPARE(normalized.at(2).startSeconds, 10.0);
        QCOMPARE(normalized.at(2).endSeconds, 10.5);
        QCOMPARE(normalized.at(2).x, 1920.0);
        QCOMPARE(normalized.at(2).y, 0.0);
        QCOMPARE(normalized.at(2).zoom, kMaximumZoom);
        for (int index = 1; index < normalized.size(); ++index)
            QVERIFY(normalized.at(index).startSeconds >= normalized.at(index - 1).endSeconds + kEaseSeconds - 1e-9);
    }

    void zoomEasesInHoldsAndEasesOut()
    {
        const QList<Keyframe> keyframes{{2.0, 4.0, 960.0, 540.0, 3.0}};
        QCOMPARE(zoomAt(keyframes, 1.0), 1.0);
        QCOMPARE(zoomAt(keyframes, 2.0), 1.0);
        QVERIFY(qAbs(zoomAt(keyframes, 2.25) - 2.0) < 1e-9);
        QCOMPARE(zoomAt(keyframes, 2.5), 3.0);
        QCOMPARE(zoomAt(keyframes, 3.9), 3.0);
        QVERIFY(qAbs(zoomAt(keyframes, 4.25) - 2.0) < 1e-9);
        QCOMPARE(zoomAt(keyframes, 4.5), 1.0);
        QCOMPARE(zoomAt({}, 3.0), 1.0);
    }

    void windowStaysInsideTheFrame()
    {
        const QList<Keyframe> keyframes{{0.0, 5.0, 1900.0, 20.0, 2.0}};
        const Window window = windowAt(keyframes, 2.0, 1920, 1080);
        QCOMPARE(window.width, 960.0);
        QCOMPARE(window.height, 540.0);
        QCOMPARE(window.x, 960.0);
        QCOMPARE(window.y, 0.0);

        const Window idle = windowAt(keyframes, 9.0, 1920, 1080);
        QCOMPARE(idle.x, 0.0);
        QCOMPARE(idle.width, 1920.0);
    }

    void zoomFilterShiftsKeyframesToTheRange()
    {
        const QList<Keyframe> keyframes{
            {1.0, 2.0, 800.0, 450.0, 2.0},
            {10.0, 11.0, 100.0, 100.0, 1.5},
            {30.0, 31.0, 100.0, 100.0, 3.0},
        };
        const QString filter = zoomFilter(keyframes, 10.5, 15.0, 1600, 900, 60.0);
        QVERIFY(filter.startsWith(QStringLiteral("fps=60.000,zoompan=z='1+")));
        QVERIFY(filter.endsWith(QStringLiteral(":d=1:s=1600x900:fps=60.000")));
        QVERIFY(filter.contains(QStringLiteral("0.5000*(1-cos(PI*clip((it+0.5000)/0.5000,0,1)))")));
        QVERIFY(filter.contains(QStringLiteral("(1+cos(PI*clip((it-0.5000)/0.5000,0,1)))")));
        QVERIFY(!filter.contains(QStringLiteral("2.0000*(")));
        QVERIFY(!filter.contains(QStringLiteral("1.0000*(")));
        QVERIFY(filter.contains(QStringLiteral("x='clip(800.0000+-700.0000*gte(it,-0.5000)*lt(it,1.0000)-iw/zoom/2,0,iw-iw/zoom)'")));

        QVERIFY(zoomFilter(keyframes, 40.0, 5.0, 1600, 900, 60.0).isEmpty());
        QVERIFY(zoomFilter({}, 0.0, 5.0, 1600, 900, 60.0).isEmpty());
        QVERIFY(zoomFilter(keyframes, 0.0, 5.0, 0, 0, 60.0).isEmpty());
    }

    void variantRoundTrip()
    {
        const QList<Keyframe> keyframes{{1.0, 3.0, 10.0, 20.0, 1.5}};
        const QList<Keyframe> read = keyframesFromVariant(keyframesToVariant(keyframes));
        QCOMPARE(read.size(), 1);
        QCOMPARE(read.first().startSeconds, 1.0);
        QCOMPARE(read.first().endSeconds, 3.0);
        QCOMPARE(read.first().x, 10.0);
        QCOMPARE(read.first().y, 20.0);
        QCOMPARE(read.first().zoom, 1.5);
    }

    void exportsRunTheZoomBeforeCutsAndPrefilters()
    {
        const QString zoom = QStringLiteral("fps=30.000,zoompan=z='2'");
        ExportPresets::ExportRange plain;
        plain.source = QStringLiteral("in.mp4");
        plain.durationSeconds = 4.0;
        plain.zoomFilter = zoom;
        const QStringList video = ExportPresets::videoArguments(
            {plain, QStringLiteral("tmix=frames=3"), QStringLiteral("libx264"), {}, 1.0, 1, QStringLiteral("out.mp4")});
        QCOMPARE(video.at(video.indexOf(QStringLiteral("-vf")) + 1), zoom + QStringLiteral(",tmix=frames=3"));

        const QStringList gif = ExportPresets::gifArguments({plain, {}, 480, 15, QStringLiteral("out.gif")});
        QVERIFY(gif.at(gif.indexOf(QStringLiteral("-vf")) + 1).startsWith(zoom + QStringLiteral(",fps=15")));

        ExportPresets::ExportRange segmented = plain;
        segmented.segments = {{0.0, 1.0, 1.0, false}, {2.0, 4.0, 2.0, false}};
        segmented.frameRate = 30.0;
        const QString graph = ExportPresets::segmentFilter(segmented, QStringLiteral("tmix=frames=3"), 1, 1.0);
        QVERIFY(graph.startsWith(QStringLiteral("[0:v:0]") + zoom + QStringLiteral(",split=2[vs0][vs1];")));
        QVERIFY(graph.endsWith(QStringLiteral("[vcat]tmix=frames=3[vout]")));

        ExportPresets::SizeLimitPlan size;
        size.range = plain;
        size.videoKbps = 1000;
        const QStringList pass = ExportPresets::sizeLimitPassArguments(size, 1);
        QVERIFY(pass.at(pass.indexOf(QStringLiteral("-vf")) + 1).startsWith(zoom + QStringLiteral(",crop=")));
    }
};

QTEST_GUILESS_MAIN(AutoZoomTests)
#include "autozoom.moc"
