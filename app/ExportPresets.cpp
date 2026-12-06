#include "ExportPresets.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtGlobal>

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
    arguments.append({
        QStringLiteral("-map"), QStringLiteral("0:v:0"),
        QStringLiteral("-vf"), gifFilter(plan.prefilter, plan.width, plan.fps),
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
    arguments.append({QStringLiteral("-vf"), filters.join(QLatin1Char(','))});
    arguments.append({QStringLiteral("-map"), QStringLiteral("0:v:0")});
    const bool keepAudio = pass == 2 && plan.audioKbps > 0;
    if (keepAudio)
        arguments.append({QStringLiteral("-map"), QStringLiteral("0:a?")});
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
        if (gain < 0.999)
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
