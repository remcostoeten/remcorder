#include "ExportPresets.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QVariantMap>
#include <QtGlobal>

#include <algorithm>
#include <cmath>

namespace ExportPresets {

namespace {

constexpr double kBytesPerMegabyte = 1000.0 * 1000.0;

QStringList rangeArguments(const ExportRange &range)
{
    return {
        QStringLiteral("-hide_banner"),
        QStringLiteral("-loglevel"), QStringLiteral("error"),
        QStringLiteral("-nostdin"),
        QStringLiteral("-y"),
        QStringLiteral("-ss"), QString::number(range.startSeconds, 'f', 3),
        QStringLiteral("-i"), range.source,
        QStringLiteral("-t"), QString::number(range.durationSeconds, 'f', 3),
    };
}

QStringList progressArguments()
{
    return {
        QStringLiteral("-progress"), QStringLiteral("pipe:1"),
        QStringLiteral("-nostats"),
    };
}

QString seconds(double value)
{
    return QString::number(value, 'f', 3);
}

QString withZoom(const ExportRange &range, const QString &filter)
{
    if (range.zoomFilter.isEmpty())
        return filter;
    if (filter.isEmpty())
        return range.zoomFilter;
    return range.zoomFilter + QLatin1Char(',') + filter;
}

int graphAudioStreams(int audioStreams)
{
    return audioStreams < 0 ? 1 : audioStreams;
}

QStringList segmentGraphArguments(const ExportRange &range, const QString &videoFilter,
                                  int audioStreams, double volume)
{
    QStringList arguments{
        QStringLiteral("-filter_complex"),
        segmentFilter(range, videoFilter, audioStreams, volume),
        QStringLiteral("-map"), QStringLiteral("[vout]"),
    };
    for (int stream = 0; stream < audioStreams; ++stream)
        arguments.append({QStringLiteral("-map"), QStringLiteral("[aout%1]").arg(stream)});
    return arguments;
}

}

QList<Segment> segmentsFromVariant(const QVariantList &list)
{
    QList<Segment> segments;
    for (const QVariant &value : list) {
        const QVariantMap map = value.toMap();
        Segment segment;
        segment.startSeconds = map.value(QStringLiteral("start")).toDouble();
        segment.endSeconds = map.value(QStringLiteral("end")).toDouble();
        segment.speed = qBound(1.0, map.value(QStringLiteral("speed"), 1.0).toDouble(),
                               kMaximumSegmentSpeed);
        segment.removed = map.value(QStringLiteral("removed")).toBool();
        if (segment.endSeconds > segment.startSeconds)
            segments.append(segment);
    }
    return segments;
}

QList<Segment> keptSegments(const QList<Segment> &timeline, double startSeconds, double endSeconds)
{
    if (timeline.isEmpty()) {
        if (endSeconds - startSeconds < kMinimumSegmentSeconds)
            return {};
        return {{startSeconds, endSeconds, 1.0, false}};
    }
    QList<Segment> ordered = timeline;
    std::sort(ordered.begin(), ordered.end(), [](const Segment &left, const Segment &right) {
        return left.startSeconds < right.startSeconds;
    });
    QList<Segment> kept;
    for (const Segment &segment : ordered) {
        if (segment.removed)
            continue;
        const double start = qMax(segment.startSeconds, startSeconds);
        const double end = qMin(segment.endSeconds, endSeconds);
        if (end - start < kMinimumSegmentSeconds)
            continue;
        const double speed = qBound(1.0, segment.speed, kMaximumSegmentSpeed);
        if (!kept.isEmpty() && std::abs(kept.last().endSeconds - start) < 0.001
            && kept.last().speed == speed) {
            kept.last().endSeconds = end;
            continue;
        }
        kept.append({start, end, speed, false});
    }
    return kept;
}

bool isPlainSelection(const QList<Segment> &kept)
{
    return kept.size() == 1 && kept.first().speed == 1.0;
}

double outputSeconds(const QList<Segment> &kept)
{
    double total = 0.0;
    for (const Segment &segment : kept)
        total += (segment.endSeconds - segment.startSeconds) / qMax(1.0, segment.speed);
    return total;
}

ExportRange exportRange(const QString &source, const QList<Segment> &kept, double frameRate)
{
    ExportRange range;
    range.source = source;
    if (kept.isEmpty())
        return range;
    range.startSeconds = kept.first().startSeconds;
    range.durationSeconds = kept.last().endSeconds - range.startSeconds;
    if (!isPlainSelection(kept))
        range.segments = kept;
    range.frameRate = frameRate;
    return range;
}

QString atempoChain(double speed)
{
    QStringList chain;
    double remaining = speed;
    while (remaining > 2.0 + 1e-9) {
        chain.append(QStringLiteral("atempo=2"));
        remaining /= 2.0;
    }
    if (remaining > 1.0 + 1e-9)
        chain.append(QStringLiteral("atempo=%1").arg(QString::number(remaining, 'g', 6)));
    return chain.join(QLatin1Char(','));
}

QString segmentFilter(const ExportRange &range, const QString &videoFilter, int audioStreams, double volume)
{
    const QList<Segment> &segments = range.segments;
    const int count = static_cast<int>(segments.size());
    const int streams = qMax(0, audioStreams);
    const double gain = qBound(0.0, volume, 1.0);
    QStringList parts;

    QString videoSplit = QStringLiteral("[0:v:0]%1split=%2")
                             .arg(range.zoomFilter.isEmpty() ? QString() : range.zoomFilter + QLatin1Char(','))
                             .arg(count);
    for (int index = 0; index < count; ++index)
        videoSplit += QStringLiteral("[vs%1]").arg(index);
    parts.append(videoSplit);
    for (int stream = 0; stream < streams; ++stream) {
        QString audioSplit = QStringLiteral("[0:a:%1]asplit=%2").arg(stream).arg(count);
        for (int index = 0; index < count; ++index)
            audioSplit += QStringLiteral("[as%1_%2]").arg(stream).arg(index);
        parts.append(audioSplit);
    }

    QString concatInputs;
    for (int index = 0; index < count; ++index) {
        const Segment &segment = segments.at(index);
        const QString from = seconds(segment.startSeconds - range.startSeconds);
        const QString to = seconds(segment.endSeconds - range.startSeconds);
        const bool fast = segment.speed > 1.0;
        QString video = QStringLiteral("[vs%1]trim=start=%2:end=%3,").arg(index).arg(from, to);
        video += fast
            ? QStringLiteral("setpts=(PTS-STARTPTS)/%1").arg(QString::number(segment.speed, 'g', 6))
            : QStringLiteral("setpts=PTS-STARTPTS");
        if (fast && range.frameRate > 0.0)
            video += QStringLiteral(",fps=%1").arg(range.frameRate, 0, 'f', 3);
        parts.append(video + QStringLiteral("[v%1]").arg(index));
        concatInputs += QStringLiteral("[v%1]").arg(index);

        for (int stream = 0; stream < streams; ++stream) {
            QString audio = QStringLiteral("[as%1_%2]atrim=start=%3:end=%4,asetpts=PTS-STARTPTS")
                                .arg(stream).arg(index).arg(from, to);
            if (fast)
                audio += QLatin1Char(',') + atempoChain(segment.speed);
            if (gain < 0.999)
                audio += QStringLiteral(",volume=%1").arg(gain, 0, 'f', 3);
            parts.append(audio + QStringLiteral("[a%1_%2]").arg(index).arg(stream));
            concatInputs += QStringLiteral("[a%1_%2]").arg(index).arg(stream);
        }
    }

    QString concat = concatInputs
        + QStringLiteral("concat=n=%1:v=1:a=%2").arg(count).arg(streams)
        + (videoFilter.isEmpty() ? QStringLiteral("[vout]") : QStringLiteral("[vcat]"));
    for (int stream = 0; stream < streams; ++stream)
        concat += QStringLiteral("[aout%1]").arg(stream);
    parts.append(concat);
    if (!videoFilter.isEmpty())
        parts.append(QStringLiteral("[vcat]") + videoFilter + QStringLiteral("[vout]"));
    return parts.join(QLatin1Char(';'));
}

QStringList videoArguments(const VideoPlan &plan)
{
    QStringList arguments = rangeArguments(plan.range);
    const double gain = qBound(0.0, plan.volume, 1.0);
    const bool segmented = !plan.range.segments.isEmpty();
    const int streams = graphAudioStreams(plan.audioStreams);
    const bool keepAudio = gain > 0.001 && (!segmented || streams > 0);
    if (segmented) {
        arguments.append(segmentGraphArguments(plan.range, plan.prefilter,
                                               keepAudio ? streams : 0, gain));
    } else {
        const QString filter = withZoom(plan.range, plan.prefilter);
        if (!filter.isEmpty())
            arguments.append({QStringLiteral("-vf"), filter});
        arguments.append({QStringLiteral("-map"), QStringLiteral("0:v:0")});
        if (keepAudio)
            arguments.append({QStringLiteral("-map"), QStringLiteral("0:a?")});
    }
    arguments.append({QStringLiteral("-c:v"), plan.encoder});
    arguments.append(plan.encoderOptions);
    if (!keepAudio) {
        arguments.append(QStringLiteral("-an"));
    } else {
        if (!segmented && gain < 0.999)
            arguments.append({QStringLiteral("-af"),
                              QStringLiteral("volume=%1").arg(gain, 0, 'f', 3)});
        arguments.append({
            QStringLiteral("-c:a"), QStringLiteral("aac"),
            QStringLiteral("-b:a"), QStringLiteral("192k"),
        });
    }
    arguments.append({QStringLiteral("-movflags"), QStringLiteral("+faststart")});
    arguments.append(progressArguments());
    arguments.append(plan.output);
    return arguments;
}

bool isKnownFormat(const QString &format)
{
    return format == kVideo || format == kGif || format == kSizeLimit;
}

MediaInfo parseMediaInfo(const QByteArray &json)
{
    MediaInfo info;
    const QJsonDocument document = QJsonDocument::fromJson(json);
    if (!document.isObject())
        return info;
    const QJsonValue streams = document.object().value(QStringLiteral("streams"));
    if (!streams.isArray())
        return info;
    info.audioStreams = 0;
    for (const QJsonValue &value : streams.toArray()) {
        const QJsonObject stream = value.toObject();
        const QString type = stream.value(QStringLiteral("codec_type")).toString();
        if (type == QStringLiteral("audio")) {
            ++info.audioStreams;
        } else if (type == QStringLiteral("video") && info.width <= 0) {
            const int width = stream.value(QStringLiteral("width")).toInt();
            const int height = stream.value(QStringLiteral("height")).toInt();
            if (width > 0 && height > 0) {
                info.width = width;
                info.height = height;
            }
        }
    }
    return info;
}

int sizeLimitAudioKbps(bool keepAudio, int audioStreams)
{
    if (!keepAudio || audioStreams == 0)
        return 0;
    return qMax(1, audioStreams) * kSizeLimitAudioKbps;
}

int sizeLimitVideoKbps(double seconds, int limitMegabytes, int audioKbps)
{
    if (seconds <= 0.0 || limitMegabytes <= 0)
        return 0;
    const double budgetKbps = limitMegabytes * kBytesPerMegabyte * 8.0
        * kSizeLimitSafetyMargin / 1000.0 / seconds;
    const int videoKbps = static_cast<int>(std::floor(budgetKbps)) - qMax(0, audioKbps);
    if (videoKbps < kMinimumVideoKbps)
        return 0;
    return qMin(videoKbps, kMaximumVideoKbps);
}

qint64 bitrateEstimateBytes(double seconds, int totalKbps)
{
    if (seconds <= 0.0 || totalKbps <= 0)
        return 0;
    return static_cast<qint64>(std::llround(totalKbps * 1000.0 / 8.0 * seconds));
}

qint64 videoEstimateBytes(qint64 sourceBytes, double sourceSeconds, double selectedSeconds)
{
    if (sourceBytes <= 0 || sourceSeconds <= 0.0 || selectedSeconds <= 0.0)
        return 0;
    const double share = qMin(1.0, selectedSeconds / sourceSeconds);
    return static_cast<qint64>(std::llround(sourceBytes * share));
}

int gifOutputWidth(int sourceWidth, int requestedWidth)
{
    if (requestedWidth <= 0)
        return qMax(0, sourceWidth);
    if (sourceWidth > 0 && requestedWidth >= sourceWidth)
        return sourceWidth;
    return requestedWidth;
}

qint64 gifEstimateBytes(int sourceWidth, int sourceHeight, int requestedWidth, int fps, double seconds)
{
    if (sourceWidth <= 0 || sourceHeight <= 0 || fps <= 0 || seconds <= 0.0)
        return 0;
    const int width = gifOutputWidth(sourceWidth, requestedWidth);
    const double height = std::round(static_cast<double>(sourceHeight) * width / sourceWidth);
    const double frames = std::ceil(seconds * fps);
    return static_cast<qint64>(std::llround(width * height * frames * kGifBytesPerPixel));
}

QString outputStem(const QString &baseName, const QString &format, bool motionBlur, int limitMegabytes)
{
    QString stem = baseName + QStringLiteral("-trim");
    if (motionBlur)
        stem += QStringLiteral("-blur");
    if (format == kSizeLimit && limitMegabytes > 0)
        stem += QStringLiteral("-%1mb").arg(limitMegabytes);
    return stem;
}

QString outputSuffix(const QString &format)
{
    return format == kGif ? QStringLiteral("gif") : QStringLiteral("mp4");
}

QString gifFilter(const QString &prefilter, int width, int fps)
{
    QStringList chain;
    if (!prefilter.isEmpty())
        chain.append(prefilter);
    chain.append(QStringLiteral("fps=%1").arg(qMax(1, fps)));
    if (width > 0)
        chain.append(QStringLiteral("scale='min(%1,iw)':-1:flags=lanczos").arg(width));
    chain.append(QStringLiteral("split[frames][source]"));
    return chain.join(QLatin1Char(','))
        + QStringLiteral(";[frames]palettegen=stats_mode=diff[palette]"
                         ";[source][palette]paletteuse=dither=bayer:bayer_scale=5:diff_mode=rectangle");
}

QStringList gifArguments(const GifPlan &plan)
{
    QStringList arguments = rangeArguments(plan.range);
    if (plan.range.segments.isEmpty())
        arguments.append({QStringLiteral("-map"), QStringLiteral("0:v:0"), QStringLiteral("-vf"),
                          gifFilter(withZoom(plan.range, plan.prefilter), plan.width, plan.fps)});
    else
        arguments.append(segmentGraphArguments(plan.range, gifFilter(plan.prefilter, plan.width, plan.fps), 0, 1.0));
    arguments.append({
        QStringLiteral("-an"),
        QStringLiteral("-loop"), QStringLiteral("0"),
    });
    arguments.append(progressArguments());
    arguments.append(plan.output);
    return arguments;
}

QStringList sizeLimitPassArguments(const SizeLimitPlan &plan, int pass)
{
    QStringList arguments = rangeArguments(plan.range);
    QStringList filters;
    if (!plan.prefilter.isEmpty())
        filters.append(plan.prefilter);
    filters.append(QStringLiteral("crop=trunc(iw/2)*2:trunc(ih/2)*2:0:0"));
    const bool segmented = !plan.range.segments.isEmpty();
    const int streams = graphAudioStreams(plan.audioStreams);
    const bool keepAudio = pass == 2 && plan.audioKbps > 0 && (!segmented || streams > 0);
    if (segmented) {
        arguments.append(segmentGraphArguments(plan.range, filters.join(QLatin1Char(',')),
                                               keepAudio ? streams : 0, plan.volume));
    } else {
        arguments.append({QStringLiteral("-vf"), withZoom(plan.range, filters.join(QLatin1Char(',')))});
        arguments.append({QStringLiteral("-map"), QStringLiteral("0:v:0")});
        if (keepAudio)
            arguments.append({QStringLiteral("-map"), QStringLiteral("0:a?")});
    }
    arguments.append({
        QStringLiteral("-c:v"), QStringLiteral("libx264"),
        QStringLiteral("-preset"), QStringLiteral("medium"),
        QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p"),
        QStringLiteral("-b:v"), QStringLiteral("%1k").arg(plan.videoKbps),
        QStringLiteral("-pass"), QString::number(pass),
        QStringLiteral("-passlogfile"), plan.passLogPrefix,
    });
    if (pass == 1) {
        arguments.append({QStringLiteral("-an"), QStringLiteral("-f"), QStringLiteral("null")});
        arguments.append(progressArguments());
        arguments.append(QStringLiteral("-"));
        return arguments;
    }
    if (!keepAudio) {
        arguments.append(QStringLiteral("-an"));
    } else {
        const double gain = qBound(0.0, plan.volume, 1.0);
        if (!segmented && gain < 0.999)
            arguments.append({QStringLiteral("-af"),
                              QStringLiteral("volume=%1").arg(gain, 0, 'f', 3)});
        arguments.append({
            QStringLiteral("-c:a"), QStringLiteral("aac"),
            QStringLiteral("-b:a"), QStringLiteral("%1k").arg(plan.audioKbps),
        });
    }
    arguments.append({QStringLiteral("-movflags"), QStringLiteral("+faststart")});
    arguments.append(progressArguments());
    arguments.append(plan.output);
    return arguments;
}

}
