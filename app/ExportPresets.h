#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

namespace ExportPresets {

inline const QString kVideo = QStringLiteral("video");
inline const QString kGif = QStringLiteral("gif");
inline const QString kSizeLimit = QStringLiteral("size");

constexpr int kSizeLimitAudioKbps = 128;
constexpr int kMinimumVideoKbps = 150;
constexpr int kMaximumVideoKbps = 16000;
constexpr double kSizeLimitSafetyMargin = 0.94;
constexpr double kGifBytesPerPixel = 0.04;

struct MediaInfo
{
    int width = 0;
    int height = 0;
    int audioStreams = -1;
};

struct ExportRange
{
    QString source;
    double startSeconds = 0.0;
    double durationSeconds = 0.0;
};

struct SizeLimitPlan
{
    ExportRange range;
    QString prefilter;
    int videoKbps = 0;
    int audioKbps = 0;
    double volume = 1.0;
    QString passLogPrefix;
    QString output;
};

struct GifPlan
{
    ExportRange range;
    QString prefilter;
    int width = 0;
    int fps = 15;
    QString output;
};

/**
 * @name isKnownFormat
 * @description Tells whether a format string is one of the supported exports:
 * video, gif or size.
 *
 * @example
 * if (!isKnownFormat(format)) return;
 */
bool isKnownFormat(const QString &format);

/**
 * @name parseMediaInfo
 * @description Reads the first video stream's dimensions and the number of
 * audio streams from ffprobe JSON output. Unknown values stay 0 for the
 * dimensions and -1 for the audio stream count.
 *
 * @example
 * const MediaInfo info = parseMediaInfo(probe.readAllStandardOutput());
 */
MediaInfo parseMediaInfo(const QByteArray &json);

/**
 * @name sizeLimitAudioKbps
 * @description Returns the combined audio bitrate a size-limited export keeps
 * for every audio stream, 0 when the audio is muted or the source has none, and
 * one stream's worth when the stream count is unknown.
 *
 * @example
 * const int kbps = sizeLimitAudioKbps(true, info.audioStreams);
 */
int sizeLimitAudioKbps(bool keepAudio, int audioStreams);

/**
 * @name sizeLimitVideoKbps
 * @description Returns the video bitrate that keeps a range of the given length
 * under the size limit after the audio bitrate and a safety margin, or 0 when
 * the range is too long to reach a watchable bitrate.
 *
 * @example
 * const int kbps = sizeLimitVideoKbps(30.0, 10, kSizeLimitAudioKbps);
 */
int sizeLimitVideoKbps(double seconds, int limitMegabytes, int audioKbps);

/**
 * @name bitrateEstimateBytes
 * @description Estimates the file size of an encode at a fixed total bitrate.
 *
 * @example
 * const qint64 bytes = bitrateEstimateBytes(30.0, 2300 + 128);
 */
qint64 bitrateEstimateBytes(double seconds, int totalKbps);

/**
 * @name videoEstimateBytes
 * @description Estimates the size of a plain trim by scaling the source size to
 * the selected share of its duration.
 *
 * @example
 * const qint64 bytes = videoEstimateBytes(info.size(), 120.0, 30.0);
 */
qint64 videoEstimateBytes(qint64 sourceBytes, double sourceSeconds, double selectedSeconds);

/**
 * @name gifOutputWidth
 * @description Resolves the GIF width, where 0 or anything wider than the
 * source keeps the source width. With an unknown source width it returns the
 * requested width, which the filter caps at the source width.
 *
 * @example
 * const int width = gifOutputWidth(1920, 720);
 */
int gifOutputWidth(int sourceWidth, int requestedWidth);

/**
 * @name gifEstimateBytes
 * @description Gives a rough GIF size from the output dimensions, frame rate
 * and length, tuned for screen recordings with mostly static content.
 *
 * @example
 * const qint64 bytes = gifEstimateBytes(1920, 1080, 480, 15, 8.0);
 */
qint64 gifEstimateBytes(int sourceWidth, int sourceHeight, int requestedWidth, int fps, double seconds);

/**
 * @name outputStem
 * @description Builds the export file name without extension in the editor's
 * naming style, such as recording-trim, recording-trim-blur or
 * recording-trim-25mb.
 *
 * @example
 * const QString stem = outputStem("recording", kSizeLimit, false, 25);
 */
QString outputStem(const QString &baseName, const QString &format, bool motionBlur, int limitMegabytes);

/**
 * @name outputSuffix
 * @description Returns the file extension for an export format.
 *
 * @example
 * const QString suffix = outputSuffix(kGif);
 */
QString outputSuffix(const QString &format);

/**
 * @name gifFilter
 * @description Builds a single filtergraph that resamples, scales down to at
 * most the given width without upscaling, generates a palette and applies it,
 * after an optional prefilter such as motion blur.
 *
 * @example
 * const QString filter = gifFilter({}, 480, 15);
 */
QString gifFilter(const QString &prefilter, int width, int fps);

/**
 * @name gifArguments
 * @description Builds the FFmpeg arguments for a palette based GIF export that
 * reports progress on stdout.
 *
 * @example
 * process.start(ffmpeg, gifArguments(plan));
 */
QStringList gifArguments(const GifPlan &plan);

/**
 * @name sizeLimitPassArguments
 * @description Builds the FFmpeg arguments for one pass of a two-pass libx264
 * encode. Pass 1 analyses video only and writes nothing; pass 2 writes the
 * output with every audio stream at the plan's per-stream bitrate. Frames are
 * cropped to even dimensions for yuv420p.
 *
 * @example
 * const QStringList first = sizeLimitPassArguments(plan, 1);
 * const QStringList second = sizeLimitPassArguments(plan, 2);
 */
QStringList sizeLimitPassArguments(const SizeLimitPlan &plan, int pass);

}
