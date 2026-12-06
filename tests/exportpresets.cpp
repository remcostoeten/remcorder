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

    void segmentsFromQmlAreClampedAndValidated()
    {
        const QVariantList list{
            QVariantMap{{"start", 0.0}, {"end", 2.0}, {"speed", 1.0}, {"removed", false}},
            QVariantMap{{"start", 2.0}, {"end", 4.0}, {"speed", 32.0}, {"removed", true}},
            QVariantMap{{"start", 4.0}, {"end", 4.0}},
            QVariantMap{{"start", 4.0}, {"end", 6.0}, {"speed", 0.25}},
        };
        const QList<Segment> segments = segmentsFromVariant(list);
        QCOMPARE(segments.size(), 3);
        QCOMPARE(segments.at(1).speed, kMaximumSegmentSpeed);
        QVERIFY(segments.at(1).removed);
        QCOMPARE(segments.at(2).speed, 1.0);
    }

    void keptSegmentsClipToTheTrimAndDropRemovedParts()
    {
        const QList<Segment> timeline{
            {0.0, 4.0, 1.0, false},
            {4.0, 6.0, 1.0, true},
            {6.0, 10.0, 4.0, false},
            {10.0, 20.0, 1.0, false},
        };
        const QList<Segment> kept = keptSegments(timeline, 1.0, 12.0);
        QCOMPARE(kept.size(), 3);
        QCOMPARE(kept.at(0).startSeconds, 1.0);
        QCOMPARE(kept.at(0).endSeconds, 4.0);
        QCOMPARE(kept.at(1).speed, 4.0);
        QCOMPARE(kept.at(2).startSeconds, 10.0);
        QCOMPARE(kept.at(2).endSeconds, 12.0);
        QCOMPARE(outputSeconds(kept), 3.0 + 1.0 + 2.0);
        QVERIFY(!isPlainSelection(kept));
    }

    void splitsWithoutEditsStayAPlainTrim()
    {
        const QList<Segment> kept = keptSegments({{0.0, 3.0, 1.0, false}, {3.0, 8.0, 1.0, false}}, 1.0, 7.0);
        QCOMPARE(kept.size(), 1);
        QVERIFY(isPlainSelection(kept));
        const ExportRange range = exportRange("in.mp4", kept, 60.0);
        QCOMPARE(range.startSeconds, 1.0);
        QCOMPARE(range.durationSeconds, 6.0);
        QVERIFY(range.segments.isEmpty());
    }

    void emptyTimelineKeepsTheWholeRange()
    {
        const QList<Segment> kept = keptSegments({}, 2.0, 5.0);
        QCOMPARE(kept.size(), 1);
        QCOMPARE(outputSeconds(kept), 3.0);
        QVERIFY(keptSegments({{0.0, 5.0, 1.0, true}}, 0.0, 5.0).isEmpty());
    }

    void removingTheFirstSegmentMovesTheReadStart()
    {
        const QList<Segment> kept = keptSegments({{0.0, 2.0, 1.0, true}, {2.0, 5.0, 2.0, false}}, 0.0, 5.0);
        const ExportRange range = exportRange("in.mp4", kept, 30.0);
        QCOMPARE(range.startSeconds, 2.0);
        QCOMPARE(range.durationSeconds, 3.0);
        QCOMPARE(range.segments.size(), 1);
    }

    void atempoChainsFactorsOfTwo()
    {
        QCOMPARE(atempoChain(1.0), QString());
        QCOMPARE(atempoChain(2.0), QStringLiteral("atempo=2"));
        QCOMPARE(atempoChain(4.0), QStringLiteral("atempo=2,atempo=2"));
        QCOMPARE(atempoChain(8.0), QStringLiteral("atempo=2,atempo=2,atempo=2"));
        QCOMPARE(atempoChain(3.0), QStringLiteral("atempo=2,atempo=1.5"));
    }

    void segmentFilterTrimsSpeedsUpAndConcats()
    {
        ExportRange range{"in.mp4", 1.0, 9.0, {{1.0, 3.0, 1.0, false}, {6.0, 10.0, 4.0, false}}, 60.0};
        QCOMPARE(segmentFilter(range, {}, 1, 0.5),
                 QStringLiteral("[0:v:0]split=2[vs0][vs1]"
                                ";[0:a:0]asplit=2[as0_0][as0_1]"
                                ";[vs0]trim=start=0.000:end=2.000,setpts=PTS-STARTPTS[v0]"
                                ";[as0_0]atrim=start=0.000:end=2.000,asetpts=PTS-STARTPTS,volume=0.500[a0_0]"
                                ";[vs1]trim=start=5.000:end=9.000,setpts=(PTS-STARTPTS)/4,fps=60.000[v1]"
                                ";[as0_1]atrim=start=5.000:end=9.000,asetpts=PTS-STARTPTS,atempo=2,atempo=2,volume=0.500[a1_0]"
                                ";[v0][a0_0][v1][a1_0]concat=n=2:v=1:a=1[vout][aout0]"));
    }

    void segmentFilterWithoutAudioRunsTheVideoFilterLast()
    {
        ExportRange range{"in.mp4", 0.0, 4.0, {{0.0, 1.0, 1.0, false}, {3.0, 4.0, 2.0, false}}};
        const QString graph = segmentFilter(range, QStringLiteral("fps=60.000,tmix=frames=3"), 0, 1.0);
        QVERIFY(!graph.contains(QStringLiteral("0:a")));
        QVERIFY(!graph.contains(QStringLiteral(",fps=0")));
        QVERIFY(graph.contains(QStringLiteral("[v0][v1]concat=n=2:v=1:a=0[vcat]")));
        QVERIFY(graph.endsWith(QStringLiteral(";[vcat]fps=60.000,tmix=frames=3[vout]")));
    }

    void segmentFilterJoinsEveryAudioStream()
    {
        ExportRange range{"in.mp4", 0.0, 4.0, {{0.0, 1.0, 1.0, false}, {3.0, 4.0, 1.0, false}}};
        const QString graph = segmentFilter(range, {}, 2, 1.0);
        QVERIFY(graph.contains(QStringLiteral("[0:a:1]asplit=2[as1_0][as1_1]")));
        QVERIFY(graph.contains(QStringLiteral("[v0][a0_0][a0_1][v1][a1_0][a1_1]concat=n=2:v=1:a=2[vout][aout0][aout1]")));
        QVERIFY(!graph.contains(QStringLiteral("volume=")));
    }

    void plainVideoArgumentsMatchTheSimpleTrim()
    {
        const VideoPlan plan{{"in.mp4", 1.5, 4.0}, {}, "libx264", {"-crf", "18"}, 0.5, -1, "out.mp4"};
        const QStringList arguments = videoArguments(plan);
        QCOMPARE(arguments.at(arguments.indexOf(QStringLiteral("-ss")) + 1), QStringLiteral("1.500"));
        QCOMPARE(arguments.at(arguments.indexOf(QStringLiteral("-t")) + 1), QStringLiteral("4.000"));
        QVERIFY(!arguments.contains(QStringLiteral("-vf")));
        QVERIFY(!arguments.contains(QStringLiteral("-filter_complex")));
        QVERIFY(arguments.contains(QStringLiteral("0:a?")));
        QCOMPARE(arguments.at(arguments.indexOf(QStringLiteral("-af")) + 1), QStringLiteral("volume=0.500"));
        QCOMPARE(arguments.at(arguments.indexOf(QStringLiteral("-crf")) + 1), QStringLiteral("18"));
        QCOMPARE(arguments.last(), QStringLiteral("out.mp4"));
    }

    void segmentedVideoArgumentsMapTheGraphOutputs()
    {
        ExportRange range{"in.mp4", 0.0, 4.0, {{0.0, 1.0, 1.0, false}, {3.0, 4.0, 8.0, false}}, 30.0};
        const VideoPlan plan{range, QStringLiteral("fps=30.000"), "libx264", {}, 1.0, 2, "out.mp4"};
        const QStringList arguments = videoArguments(plan);
        QCOMPARE(arguments.at(arguments.indexOf(QStringLiteral("-filter_complex")) + 1),
                 segmentFilter(range, QStringLiteral("fps=30.000"), 2, 1.0));
        QVERIFY(arguments.contains(QStringLiteral("[vout]")));
        QVERIFY(arguments.contains(QStringLiteral("[aout0]")));
        QVERIFY(arguments.contains(QStringLiteral("[aout1]")));
        QVERIFY(!arguments.contains(QStringLiteral("-af")));
        QVERIFY(!arguments.contains(QStringLiteral("0:a?")));
        QVERIFY(!arguments.contains(QStringLiteral("-an")));
    }

    void segmentedVideoWithoutAudioDropsIt()
    {
        ExportRange range{"in.mp4", 0.0, 4.0, {{0.0, 1.0, 1.0, false}, {3.0, 4.0, 2.0, false}}};
        const QStringList silent = videoArguments({range, {}, "libx264", {}, 1.0, 0, "out.mp4"});
        QVERIFY(silent.contains(QStringLiteral("-an")));
        QVERIFY(!silent.contains(QStringLiteral("[aout0]")));
        const QStringList muted = videoArguments({range, {}, "libx264", {}, 0.0, 1, "out.mp4"});
        QVERIFY(muted.contains(QStringLiteral("-an")));
        QVERIFY(!muted.at(muted.indexOf(QStringLiteral("-filter_complex")) + 1).contains(QStringLiteral("0:a")));
    }

    void segmentedGifRunsThePaletteAfterTheConcat()
    {
        ExportRange range{"in.mp4", 0.0, 4.0, {{0.0, 1.0, 1.0, false}, {3.0, 4.0, 2.0, false}}};
        const QStringList arguments = gifArguments({range, {}, 480, 15, "out.gif"});
        const QString graph = arguments.at(arguments.indexOf(QStringLiteral("-filter_complex")) + 1);
        QVERIFY(graph.endsWith(QStringLiteral("[vcat]") + gifFilter({}, 480, 15) + QStringLiteral("[vout]")));
        QVERIFY(!graph.contains(QStringLiteral("0:a")));
        QVERIFY(!arguments.contains(QStringLiteral("-vf")));
        QVERIFY(arguments.contains(QStringLiteral("-an")));
    }

    void segmentedSizeLimitKeepsAudioOnTheSecondPassOnly()
    {
        ExportRange range{"in.mp4", 0.0, 4.0, {{0.0, 1.0, 1.0, false}, {3.0, 4.0, 2.0, false}}};
        const SizeLimitPlan plan{range, {}, 1752, 128, 0.5, "/tmp/pass", "out.mp4", 1};
        const QStringList first = sizeLimitPassArguments(plan, 1);
        const QString firstGraph = first.at(first.indexOf(QStringLiteral("-filter_complex")) + 1);
        QVERIFY(!firstGraph.contains(QStringLiteral("0:a")));
        QVERIFY(firstGraph.endsWith(QStringLiteral("[vcat]crop=trunc(iw/2)*2:trunc(ih/2)*2:0:0[vout]")));
        QVERIFY(first.contains(QStringLiteral("-an")));

        const QStringList second = sizeLimitPassArguments(plan, 2);
        const QString secondGraph = second.at(second.indexOf(QStringLiteral("-filter_complex")) + 1);
        QVERIFY(secondGraph.contains(QStringLiteral("volume=0.500")));
        QVERIFY(second.contains(QStringLiteral("[aout0]")));
        QVERIFY(!second.contains(QStringLiteral("-af")));
        QVERIFY(!second.contains(QStringLiteral("-an")));
    }
};

QTEST_GUILESS_MAIN(ExportPresetsTests)
#include "exportpresets.moc"
