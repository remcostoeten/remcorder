#include "ExportPresets.h"

#include <QtTest>

using namespace ExportPresets;

class ExportPresetsTests : public QObject
{
    Q_OBJECT

private slots:
    void sizeLimitBitrateLeavesRoomForAudioAndMargin()
    {
        const int kbps = sizeLimitVideoKbps(40.0, 10, kSizeLimitAudioKbps);
        QCOMPARE(kbps, 1752);
        const qint64 bytes = bitrateEstimateBytes(40.0, kbps + kSizeLimitAudioKbps);
        QVERIFY(bytes < 10 * 1000 * 1000);
        QVERIFY(bytes > 9 * 1000 * 1000);
    }

    void sizeLimitBitrateWithoutAudioUsesTheWholeBudget()
    {
        QCOMPARE(sizeLimitVideoKbps(40.0, 10, 0), 1880);
    }

    void sizeLimitBitrateRejectsRangesThatCannotFit()
    {
        QCOMPARE(sizeLimitVideoKbps(1200.0, 10, kSizeLimitAudioKbps), 0);
        QCOMPARE(sizeLimitVideoKbps(0.0, 10, kSizeLimitAudioKbps), 0);
        QCOMPARE(sizeLimitVideoKbps(10.0, 0, kSizeLimitAudioKbps), 0);
    }

    void onlyKnownFormatsAreAccepted()
    {
        QVERIFY(isKnownFormat(kVideo));
        QVERIFY(isKnownFormat(kGif));
        QVERIFY(isKnownFormat(kSizeLimit));
        QVERIFY(!isKnownFormat(QStringLiteral("webm")));
        QVERIFY(!isKnownFormat(QString()));
    }

    void mediaInfoReadsDimensionsAndAudioStreams()
    {
        const MediaInfo info = parseMediaInfo(R"({"streams":[
            {"codec_type":"video","width":1921,"height":1081},
            {"codec_type":"audio"},
            {"codec_type":"audio"}]})");
        QCOMPARE(info.width, 1921);
        QCOMPARE(info.height, 1081);
        QCOMPARE(info.audioStreams, 2);

        const MediaInfo silent = parseMediaInfo(R"({"streams":[{"codec_type":"video","width":640,"height":480}]})");
        QCOMPARE(silent.audioStreams, 0);

        const MediaInfo broken = parseMediaInfo("not json");
        QCOMPARE(broken.width, 0);
        QCOMPARE(broken.height, 0);
        QCOMPARE(broken.audioStreams, -1);
    }

    void sizeLimitAudioFollowsTheSourceStreams()
    {
        QCOMPARE(sizeLimitAudioKbps(true, 1), kSizeLimitAudioKbps);
        QCOMPARE(sizeLimitAudioKbps(true, 2), 2 * kSizeLimitAudioKbps);
        QCOMPARE(sizeLimitAudioKbps(true, 0), 0);
        QCOMPARE(sizeLimitAudioKbps(true, -1), kSizeLimitAudioKbps);
        QCOMPARE(sizeLimitAudioKbps(false, 2), 0);
    }

    void sizeLimitBitrateIsCappedForShortRanges()
    {
        QCOMPARE(sizeLimitVideoKbps(1.0, 50, kSizeLimitAudioKbps), kMaximumVideoKbps);
    }

    void videoEstimateScalesWithTheSelection()
    {
        QCOMPARE(videoEstimateBytes(1000, 100.0, 25.0), 250);
        QCOMPARE(videoEstimateBytes(1000, 100.0, 200.0), 1000);
        QCOMPARE(videoEstimateBytes(0, 100.0, 25.0), 0);
    }

    void gifWidthNeverUpscales()
    {
        QCOMPARE(gifOutputWidth(1920, 480), 480);
        QCOMPARE(gifOutputWidth(640, 720), 640);
        QCOMPARE(gifOutputWidth(1920, 0), 1920);
        QCOMPARE(gifOutputWidth(0, 480), 480);
    }

    void gifEstimateFollowsOutputPixels()
    {
        const qint64 small = gifEstimateBytes(1920, 1080, 480, 15, 4.0);
        QCOMPARE(small, qint64(std::llround(480 * 270 * 60 * kGifBytesPerPixel)));
        QVERIFY(gifEstimateBytes(1920, 1080, 720, 15, 4.0) > small);
        QVERIFY(gifEstimateBytes(1920, 1080, 480, 24, 4.0) > small);
        QCOMPARE(gifEstimateBytes(0, 0, 480, 15, 4.0), 0);
    }

    void outputNamesFollowTheTrimStyle()
    {
        QCOMPARE(outputStem("recording", kVideo, false, 25), QStringLiteral("recording-trim"));
        QCOMPARE(outputStem("recording", kVideo, true, 25), QStringLiteral("recording-trim-blur"));
        QCOMPARE(outputStem("recording", kGif, false, 25), QStringLiteral("recording-trim"));
        QCOMPARE(outputStem("recording", kSizeLimit, false, 25), QStringLiteral("recording-trim-25mb"));
        QCOMPARE(outputStem("recording", kSizeLimit, true, 10), QStringLiteral("recording-trim-blur-10mb"));
        QCOMPARE(outputSuffix(kGif), QStringLiteral("gif"));
        QCOMPARE(outputSuffix(kSizeLimit), QStringLiteral("mp4"));
        QCOMPARE(outputSuffix(kVideo), QStringLiteral("mp4"));
    }

    void gifFilterBuildsThePaletteInOneGraph()
    {
        QCOMPARE(gifFilter({}, 480, 15),
                 QStringLiteral("fps=15,scale='min(480,iw)':-1:flags=lanczos,split[frames][source]"
                                ";[frames]palettegen=stats_mode=diff[palette]"
                                ";[source][palette]paletteuse=dither=bayer:bayer_scale=5:diff_mode=rectangle"));
        const QString blurred = gifFilter(QStringLiteral("fps=60.000,tmix=frames=3"), 0, 10);
        QVERIFY(blurred.startsWith(QStringLiteral("fps=60.000,tmix=frames=3,fps=10,split[frames][source];")));
        QVERIFY(!blurred.contains(QStringLiteral(",scale=")));
    }

    void gifArgumentsDropAudioAndLoop()
    {
        const QStringList arguments = gifArguments({{"in.mp4", 1.5, 4.0}, {}, 480, 15, "out.gif"});
        QVERIFY(arguments.contains(QStringLiteral("-an")));
        QCOMPARE(arguments.at(arguments.indexOf(QStringLiteral("-ss")) + 1), QStringLiteral("1.500"));
        QCOMPARE(arguments.at(arguments.indexOf(QStringLiteral("-t")) + 1), QStringLiteral("4.000"));
        QCOMPARE(arguments.at(arguments.indexOf(QStringLiteral("-loop")) + 1), QStringLiteral("0"));
        QCOMPARE(arguments.at(arguments.indexOf(QStringLiteral("-vf")) + 1), gifFilter({}, 480, 15));
        QVERIFY(arguments.contains(QStringLiteral("pipe:1")));
        QCOMPARE(arguments.last(), QStringLiteral("out.gif"));
    }

    void sizeLimitFirstPassAnalysesVideoOnly()
    {
        const SizeLimitPlan plan{{"in.mp4", 0.0, 40.0}, {}, 1752, 128, 0.5, "/tmp/pass", "out.mp4"};
        const QStringList arguments = sizeLimitPassArguments(plan, 1);
        QCOMPARE(arguments.at(arguments.indexOf(QStringLiteral("-pass")) + 1), QStringLiteral("1"));
        QCOMPARE(arguments.at(arguments.indexOf(QStringLiteral("-passlogfile")) + 1), QStringLiteral("/tmp/pass"));
        QCOMPARE(arguments.at(arguments.indexOf(QStringLiteral("-b:v")) + 1), QStringLiteral("1752k"));
        QCOMPARE(arguments.at(arguments.indexOf(QStringLiteral("-f")) + 1), QStringLiteral("null"));
        QVERIFY(arguments.contains(QStringLiteral("-an")));
        QVERIFY(!arguments.contains(QStringLiteral("0:a?")));
        QCOMPARE(arguments.at(arguments.indexOf(QStringLiteral("-vf")) + 1),
                 QStringLiteral("crop=trunc(iw/2)*2:trunc(ih/2)*2:0:0"));
        QVERIFY(arguments.contains(QStringLiteral("pipe:1")));
        QCOMPARE(arguments.last(), QStringLiteral("-"));
    }

    void sizeLimitSecondPassWritesAudio()
    {
        const SizeLimitPlan plan{{"in.mp4", 0.0, 40.0}, QStringLiteral("fps=60.000"), 1752, 128, 0.5, "/tmp/pass", "out.mp4"};
        const QStringList arguments = sizeLimitPassArguments(plan, 2);
        QCOMPARE(arguments.at(arguments.indexOf(QStringLiteral("-pass")) + 1), QStringLiteral("2"));
        QCOMPARE(arguments.at(arguments.indexOf(QStringLiteral("-vf")) + 1),
                 QStringLiteral("fps=60.000,crop=trunc(iw/2)*2:trunc(ih/2)*2:0:0"));
        QVERIFY(arguments.contains(QStringLiteral("0:a?")));
        QVERIFY(!arguments.contains(QStringLiteral("0:a:0?")));
        QCOMPARE(arguments.at(arguments.indexOf(QStringLiteral("-af")) + 1), QStringLiteral("volume=0.500"));
        QCOMPARE(arguments.at(arguments.indexOf(QStringLiteral("-b:a")) + 1), QStringLiteral("128k"));
        QVERIFY(!arguments.contains(QStringLiteral("-an")));
        QCOMPARE(arguments.last(), QStringLiteral("out.mp4"));
    }

    void sizeLimitSecondPassWithoutAudioDropsIt()
    {
        const SizeLimitPlan plan{{"in.mp4", 0.0, 40.0}, {}, 1880, 0, 0.0, "/tmp/pass", "out.mp4"};
        const QStringList arguments = sizeLimitPassArguments(plan, 2);
        QVERIFY(arguments.contains(QStringLiteral("-an")));
        QVERIFY(!arguments.contains(QStringLiteral("-c:a")));
    }
};

QTEST_GUILESS_MAIN(ExportPresetsTests)
#include "exportpresets.moc"
