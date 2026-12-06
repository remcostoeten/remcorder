#include "AutoZoom.h"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QVariantMap>
#include <QtGlobal>

#include <algorithm>
#include <cmath>

namespace AutoZoom {

namespace {

QString number(double value)
{
    return QString::number(value, 'f', 4);
}

QString since(double seconds)
{
    return seconds < 0.0 ? QStringLiteral("it+%1").arg(number(-seconds))
                         : QStringLiteral("it-%1").arg(number(seconds));
}

double weight(const Keyframe &keyframe, double seconds)
{
    const double in = easing((seconds - keyframe.startSeconds) / kEaseSeconds);
    const double out = 1.0 - easing((seconds - keyframe.endSeconds) / kEaseSeconds);
    return in * out;
}

bool covers(const Keyframe &keyframe, double seconds)
{
    return seconds >= keyframe.startSeconds && seconds < keyframe.endSeconds + kEaseSeconds;
}

QString centerExpression(const QList<Keyframe> &keyframes, double frameCenter, bool horizontal)
{
    QString expression = number(frameCenter);
    for (const Keyframe &keyframe : keyframes) {
        const double offset = (horizontal ? keyframe.x : keyframe.y) - frameCenter;
        if (std::abs(offset) < 0.0001)
            continue;
        expression += QStringLiteral("+%1*gte(it,%2)*lt(it,%3)")
                          .arg(number(offset), number(keyframe.startSeconds),
                               number(keyframe.endSeconds + kEaseSeconds));
    }
    return expression;
}

struct Group
{
    double first = 0.0;
    double last = 0.0;
    double left = 0.0;
    double right = 0.0;
    double top = 0.0;
    double bottom = 0.0;
};

}

QString sidecarPath(const QString &video)
{
    const QFileInfo info(video);
    const QString suffix = info.suffix();
    const QString stem = suffix.isEmpty() ? video : video.left(video.size() - suffix.size() - 1);
    return stem + QStringLiteral(".clicks.json");
}

ClickLog parseClickLog(const QByteArray &json, int videoWidth, int videoHeight)
{
    ClickLog log;
    const QJsonDocument document = QJsonDocument::fromJson(json);
    if (!document.isObject() || videoWidth <= 0 || videoHeight <= 0)
        return log;
    const QJsonObject root = document.object();
    const QJsonObject area = root.value(QStringLiteral("area")).toObject();
    const double areaX = area.value(QStringLiteral("x")).toDouble();
    const double areaY = area.value(QStringLiteral("y")).toDouble();
    const double areaWidth = area.value(QStringLiteral("width")).toDouble();
    const double areaHeight = area.value(QStringLiteral("height")).toDouble();
    if (areaWidth <= 0.0 || areaHeight <= 0.0)
        return log;

    log.valid = true;
    log.source = root.value(QStringLiteral("source")).toString();
    for (const QJsonValue &value : root.value(QStringLiteral("events")).toArray()) {
        const QJsonObject event = value.toObject();
        if (event.value(QStringLiteral("kind")).toString() != QStringLiteral("press"))
            continue;
        const double x = event.value(QStringLiteral("x")).toDouble() - areaX;
        const double y = event.value(QStringLiteral("y")).toDouble() - areaY;
        const double seconds = event.value(QStringLiteral("t")).toDouble(-1.0);
        if (seconds < 0.0 || x < 0.0 || y < 0.0 || x > areaWidth || y > areaHeight)
            continue;
        log.clicks.append({seconds, x * videoWidth / areaWidth, y * videoHeight / areaHeight});
    }
    std::sort(log.clicks.begin(), log.clicks.end(), [](const Click &left, const Click &right) {
        return left.seconds < right.seconds;
    });
    return log;
}

double easing(double progress)
{
    return (1.0 - std::cos(M_PI * qBound(0.0, progress, 1.0))) / 2.0;
}

QList<Keyframe> keyframesFromClicks(const QList<Click> &clicks, int width, int height, double zoom)
{
    if (width <= 0 || height <= 0 || clicks.isEmpty())
        return {};
    const double level = qBound(kMinimumZoom, zoom, kMaximumZoom);
    const double viewportWidth = width / level * kViewportShare;
    const double viewportHeight = height / level * kViewportShare;

    QList<Click> ordered = clicks;
    std::sort(ordered.begin(), ordered.end(), [](const Click &left, const Click &right) {
        return left.seconds < right.seconds;
    });

    QList<Group> groups;
    for (const Click &click : std::as_const(ordered)) {
        if (!groups.isEmpty()) {
            Group &group = groups.last();
            const double left = qMin(group.left, click.x);
            const double right = qMax(group.right, click.x);
            const double top = qMin(group.top, click.y);
            const double bottom = qMax(group.bottom, click.y);
            if (click.seconds - group.last <= kGroupGapSeconds && right - left <= viewportWidth
                && bottom - top <= viewportHeight) {
                group = {group.first, click.seconds, left, right, top, bottom};
                continue;
            }
        }
        groups.append({click.seconds, click.seconds, click.x, click.x, click.y, click.y});
    }

    QList<Keyframe> keyframes;
    for (const Group &group : std::as_const(groups)) {
        keyframes.append({
            qMax(0.0, group.first - kEaseSeconds),
            group.last + kHoldSeconds,
            (group.left + group.right) / 2.0,
            (group.top + group.bottom) / 2.0,
            level,
        });
    }
    return normalizedKeyframes(keyframes, width, height);
}

QList<Keyframe> normalizedKeyframes(QList<Keyframe> keyframes, int width, int height)
{
    for (Keyframe &keyframe : keyframes) {
        keyframe.zoom = qBound(kMinimumZoom, keyframe.zoom, kMaximumZoom);
        keyframe.x = qBound(0.0, keyframe.x, static_cast<double>(qMax(0, width)));
        keyframe.y = qBound(0.0, keyframe.y, static_cast<double>(qMax(0, height)));
        keyframe.startSeconds = qMax(0.0, keyframe.startSeconds);
        keyframe.endSeconds = qMax(keyframe.endSeconds, keyframe.startSeconds + kEaseSeconds);
    }
    std::sort(keyframes.begin(), keyframes.end(), [](const Keyframe &left, const Keyframe &right) {
        return left.startSeconds < right.startSeconds;
    });

    QList<Keyframe> normalized;
    for (Keyframe keyframe : std::as_const(keyframes)) {
        if (!normalized.isEmpty()) {
            Keyframe &previous = normalized.last();
            if (keyframe.startSeconds < previous.endSeconds + kEaseSeconds) {
                previous.endSeconds = qMax(previous.startSeconds + kEaseSeconds,
                                           keyframe.startSeconds - kEaseSeconds);
                if (keyframe.startSeconds < previous.endSeconds + kEaseSeconds) {
                    keyframe.startSeconds = previous.endSeconds + kEaseSeconds;
                    keyframe.endSeconds = qMax(keyframe.endSeconds, keyframe.startSeconds + kEaseSeconds);
                }
            }
        }
        normalized.append(keyframe);
    }
    return normalized;
}

double zoomAt(const QList<Keyframe> &keyframes, double seconds)
{
    double zoom = 1.0;
    for (const Keyframe &keyframe : keyframes)
        zoom += (keyframe.zoom - 1.0) * weight(keyframe, seconds);
    return zoom;
}

Window windowAt(const QList<Keyframe> &keyframes, double seconds, int width, int height)
{
    if (width <= 0 || height <= 0)
        return {};
    const double zoom = qMax(1.0, zoomAt(keyframes, seconds));
    double centerX = width / 2.0;
    double centerY = height / 2.0;
    for (const Keyframe &keyframe : keyframes) {
        if (covers(keyframe, seconds)) {
            centerX = keyframe.x;
            centerY = keyframe.y;
        }
    }
    Window window;
    window.width = width / zoom;
    window.height = height / zoom;
    window.x = qBound(0.0, centerX - window.width / 2.0, width - window.width);
    window.y = qBound(0.0, centerY - window.height / 2.0, height - window.height);
    return window;
}

QString zoomFilter(const QList<Keyframe> &keyframes, double offsetSeconds, double durationSeconds,
                   int width, int height, double frameRate)
{
    if (width <= 0 || height <= 0 || frameRate <= 0.0)
        return {};
    QList<Keyframe> shifted;
    for (Keyframe keyframe : keyframes) {
        keyframe.startSeconds -= offsetSeconds;
        keyframe.endSeconds -= offsetSeconds;
        if (keyframe.endSeconds + kEaseSeconds <= 0.0 || keyframe.startSeconds >= durationSeconds)
            continue;
        if (keyframe.zoom <= 1.0)
            continue;
        shifted.append(keyframe);
    }
    if (shifted.isEmpty())
        return {};

    QString zoom = QStringLiteral("1");
    for (const Keyframe &keyframe : std::as_const(shifted)) {
        zoom += QStringLiteral("+%1*(1-cos(PI*clip((%2)/%3,0,1)))*(1+cos(PI*clip((%4)/%3,0,1)))/4")
                    .arg(number(keyframe.zoom - 1.0), since(keyframe.startSeconds),
                         number(kEaseSeconds), since(keyframe.endSeconds));
    }
    const QString x = QStringLiteral("clip(%1-iw/zoom/2,0,iw-iw/zoom)")
                          .arg(centerExpression(shifted, width / 2.0, true));
    const QString y = QStringLiteral("clip(%1-ih/zoom/2,0,ih-ih/zoom)")
                          .arg(centerExpression(shifted, height / 2.0, false));
    const QString rate = QString::number(frameRate, 'f', 3);
    return QStringLiteral("fps=%1,zoompan=z='%2':x='%3':y='%4':d=1:s=%5x%6:fps=%1")
        .arg(rate, zoom, x, y)
        .arg(width)
        .arg(height);
}

QList<Keyframe> keyframesFromVariant(const QVariantList &list)
{
    QList<Keyframe> keyframes;
    for (const QVariant &value : list) {
        const QVariantMap map = value.toMap();
        Keyframe keyframe;
        keyframe.startSeconds = map.value(QStringLiteral("start")).toDouble();
        keyframe.endSeconds = map.value(QStringLiteral("end")).toDouble();
        keyframe.x = map.value(QStringLiteral("x")).toDouble();
        keyframe.y = map.value(QStringLiteral("y")).toDouble();
        keyframe.zoom = map.value(QStringLiteral("zoom"), kDefaultZoom).toDouble();
        keyframes.append(keyframe);
    }
    return keyframes;
}

QVariantList keyframesToVariant(const QList<Keyframe> &keyframes)
{
    QVariantList list;
    for (const Keyframe &keyframe : keyframes) {
        list.append(QVariantMap{
            {QStringLiteral("start"), keyframe.startSeconds},
            {QStringLiteral("end"), keyframe.endSeconds},
            {QStringLiteral("x"), keyframe.x},
            {QStringLiteral("y"), keyframe.y},
            {QStringLiteral("zoom"), keyframe.zoom},
        });
    }
    return list;
}

}
