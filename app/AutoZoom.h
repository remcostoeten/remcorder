#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QVariantList>

namespace AutoZoom {

constexpr double kEaseSeconds = 0.5;
constexpr double kHoldSeconds = 1.5;
constexpr double kGroupGapSeconds = 2.5;
constexpr double kDefaultZoom = 2.0;
constexpr double kMinimumZoom = 1.25;
constexpr double kMaximumZoom = 4.0;
constexpr double kViewportShare = 0.8;

struct Click
{
    double seconds = 0.0;
    double x = 0.0;
    double y = 0.0;
};

struct ClickLog
{
    bool valid = false;
    QString source;
    QList<Click> clicks;
};

struct Keyframe
{
    double startSeconds = 0.0;
    double endSeconds = 0.0;
    double x = 0.0;
    double y = 0.0;
    double zoom = kDefaultZoom;
};

struct Window
{
    double x = 0.0;
    double y = 0.0;
    double width = 0.0;
    double height = 0.0;
};

/**
 * @name sidecarPath
 * @description Returns the path of the click log the daemon writes next to a
 * recording: the video path with its extension replaced by .clicks.json.
 *
 * @example
 * const QString path = sidecarPath("/videos/demo.webm");
 */
QString sidecarPath(const QString &video);

/**
 * @name parseClickLog
 * @description Reads a click log and maps every press inside the recorded
 * area to video pixels for a video of the given size. Moves and presses
 * outside the area are dropped; an unreadable log or unknown size is invalid.
 *
 * @example
 * const ClickLog log = parseClickLog(file.readAll(), 1920, 1080);
 */
ClickLog parseClickLog(const QByteArray &json, int videoWidth, int videoHeight);

/**
 * @name easing
 * @description Eases a 0 to 1 progress value in and out along a half cosine.
 * Values outside the range are clamped.
 *
 * @example
 * const double eased = easing(0.25);
 */
double easing(double progress);

/**
 * @name keyframesFromClicks
 * @description Groups clicks into zoom keyframes. A keyframe starts zooming in
 * one ease before its first click, keeps the group in view while further
 * clicks follow within the gap and fit the zoomed viewport, and starts
 * zooming out one hold after the last click.
 *
 * @example
 * const QList<Keyframe> keyframes = keyframesFromClicks(log.clicks, 1920, 1080);
 */
QList<Keyframe> keyframesFromClicks(const QList<Click> &clicks, int width, int height,
                                    double zoom = kDefaultZoom);

/**
 * @name normalizedKeyframes
 * @description Sorts keyframes, clamps their zoom and position, gives each
 * room to ease fully in, and shortens or shifts any keyframe so the previous
 * one has eased out before the next starts.
 *
 * @example
 * const QList<Keyframe> clean = normalizedKeyframes(edited, 1920, 1080);
 */
QList<Keyframe> normalizedKeyframes(QList<Keyframe> keyframes, int width, int height);

/**
 * @name zoomAt
 * @description Returns the zoom factor at a source time for normalized
 * keyframes, 1 outside every keyframe.
 *
 * @example
 * const double zoom = zoomAt(keyframes, 12.5);
 */
double zoomAt(const QList<Keyframe> &keyframes, double seconds);

/**
 * @name windowAt
 * @description Returns the part of the frame that is visible at a source time
 * in video pixels, kept inside the frame the same way the export crops it.
 *
 * @example
 * const Window visible = windowAt(keyframes, 12.5, 1920, 1080);
 */
Window windowAt(const QList<Keyframe> &keyframes, double seconds, int width, int height);

/**
 * @name zoomFilter
 * @description Builds the FFmpeg filters that render the zoom at the source
 * resolution: a constant frame rate so zoompan keeps timestamps, then zoompan
 * with eased expressions of the input time. Keyframe times are source times
 * and offsetSeconds is the source time FFmpeg seeks to. Returns an empty
 * string when no keyframe touches the exported range.
 *
 * @example
 * const QString filter = zoomFilter(keyframes, range.startSeconds, range.durationSeconds, 1920, 1080, 60.0);
 */
QString zoomFilter(const QList<Keyframe> &keyframes, double offsetSeconds, double durationSeconds,
                   int width, int height, double frameRate);

/**
 * @name keyframesFromVariant
 * @description Reads keyframes from QML, where each entry is a map with
 * start, end, x, y and zoom.
 *
 * @example
 * const QList<Keyframe> keyframes = keyframesFromVariant(list);
 */
QList<Keyframe> keyframesFromVariant(const QVariantList &list);

/**
 * @name keyframesToVariant
 * @description Converts keyframes to the map list QML works with.
 *
 * @example
 * return keyframesToVariant(keyframes);
 */
QVariantList keyframesToVariant(const QList<Keyframe> &keyframes);

}
