// SPDX-License-Identifier: GPL-3.0-only
/*
 *  Prism Launcher - Minecraft Launcher
 *  Copyright (C) 2022 Sefa Eyeoglu <contact@scrumplex.net>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, version 3.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <https://www.gnu.org/licenses/>.
 *
 * This file incorporates work covered by the following copyright and
 * permission notice:
 *
 *      Copyright 2013-2021 MultiMC Contributors
 *
 *      Licensed under the Apache License, Version 2.0 (the "License");
 *      you may not use this file except in compliance with the License.
 *      You may obtain a copy of the License at
 *
 *          http://www.apache.org/licenses/LICENSE-2.0
 *
 *      Unless required by applicable law or agreed to in writing, software
 *      distributed under the License is distributed on an "AS IS" BASIS,
 *      WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *      See the License for the specific language governing permissions and
 *      limitations under the License.
 */

#include "InstanceDelegate.h"
#include <QApplication>
#include <QDebug>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QTextLayout>
#include <QTextOption>
#include <QtMath>

#include <QAbstractScrollArea>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QIcon>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QFileInfo>
#include <QPointer>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTextEdit>
#include <QWidget>
#include "Application.h"
#include "BaseInstance.h"
#include "BuildConfig.h"
#include "InstanceList.h"
#include "net/ApiDownload.h"
#include "net/NetJob.h"
#include "minecraft/MinecraftInstance.h"
#include "minecraft/PackProfile.h"
#include "ui/frends/FrendsPalette.h"
#include "ui/frends/FrendsScale.h"
#include "InstanceView.h"

ListViewDelegate::ListViewDelegate(QObject* parent) : QStyledItemDelegate(parent) {}

void drawSelectionRect(QPainter* painter, const QStyleOptionViewItem& option, const QRect& rect)
{
    if ((option.state & QStyle::State_Selected))
        painter->fillRect(rect, option.palette.brush(QPalette::Highlight));
    else {
        QColor backgroundColor = option.palette.color(QPalette::Window);
        backgroundColor.setAlpha(160);
        painter->fillRect(rect, QBrush(backgroundColor));
    }
}

void drawFocusRect(QPainter* painter, const QStyleOptionViewItem& option, const QRect& rect)
{
    if (!(option.state & QStyle::State_HasFocus))
        return;
    QStyleOptionFocusRect opt;
    opt.direction = option.direction;
    opt.fontMetrics = option.fontMetrics;
    opt.palette = option.palette;
    opt.rect = rect;
    // opt.state           = option.state | QStyle::State_KeyboardFocusChange |
    // QStyle::State_Item;
    auto col = option.state & QStyle::State_Selected ? QPalette::Highlight : QPalette::Base;
    opt.backgroundColor = option.palette.color(col);
    // Apparently some widget styles expect this hint to not be set
    painter->setRenderHint(QPainter::Antialiasing, false);

    QStyle* style = option.widget ? option.widget->style() : QApplication::style();

    style->drawPrimitive(QStyle::PE_FrameFocusRect, &opt, painter, option.widget);

    painter->setRenderHint(QPainter::Antialiasing);
}

// TODO this can be made a lot prettier
void drawProgressOverlay(QPainter* painter, const QStyleOptionViewItem& option, const int value, const int maximum)
{
    if (maximum == 0 || value == maximum) {
        return;
    }

    painter->save();

    qreal percent = (qreal)value / (qreal)maximum;
    QColor color = option.palette.color(QPalette::Dark);
    color.setAlphaF(0.70f);
    painter->setBrush(color);
    painter->setPen(QPen(QBrush(), 0));
    painter->drawPie(option.rect, 90 * 16, -percent * 360 * 16);

    painter->restore();
}

void drawBadges(QPainter* painter, const QStyleOptionViewItem& option, BaseInstance* instance, QIcon::Mode mode, QIcon::State state)
{
    QList<QString> pixmaps;
    if (instance->isRunning()) {
        pixmaps.append("status-running");
    } else if (instance->hasCrashed() || instance->hasVersionBroken()) {
        pixmaps.append("status-bad");
    }
    if (instance->hasUpdateAvailable()) {
        pixmaps.append("checkupdate");
    }

    static const int itemSide = 24;
    static const int spacing = 1;
    const int itemsPerRow = qMax(1, qFloor(double(option.rect.width() + spacing) / double(itemSide + spacing)));
    const int rows = qCeil((double)pixmaps.size() / (double)itemsPerRow);
    QListIterator<QString> it(pixmaps);
    painter->translate(option.rect.topLeft());
    for (int y = 0; y < rows; ++y) {
        for (int x = 0; x < itemsPerRow; ++x) {
            if (!it.hasNext()) {
                return;
            }
            // FIXME: inject this.
            auto icon = QIcon::fromTheme(it.next());
            // opt.icon.paint(painter, iconbox, Qt::AlignCenter, mode, state);
            const QPixmap pixmap;
            // itemSide
            QRect badgeRect(option.rect.width() - x * itemSide + qMax(x - 1, 0) * spacing - itemSide,
                            y * itemSide + qMax(y - 1, 0) * spacing, itemSide, itemSide);
            icon.paint(painter, badgeRect, Qt::AlignCenter, mode, state);
        }
    }
    painter->translate(-option.rect.topLeft());
}

namespace {
const QPair<const char*, const char*> kLoaders[] = {
    { "net.fabricmc.fabric-loader", "Fabric" }, { "org.quiltmc.quilt-loader", "Quilt" },
    { "net.neoforged", "NeoForge" },             { "net.minecraftforge", "Forge" },
    { "com.mumfrey.liteloader", "LiteLoader" },
};

// Version + loader for the card subtitle. The component list only loads
// when an instance is selected/opened, so unselected cards would show
// nothing; fall back to reading mmc-pack.json directly (cached per root).
QPair<QString, QString> versionAndLoader(MinecraftInstance* minecraft)
{
    if (!minecraft)
        return {};
    QString version = minecraft->minecraftVersion();
    QString loader;
    if (minecraft->getPackProfile()) {
        for (const auto& [uid, name] : kLoaders) {
            if (!minecraft->getPackProfile()->getComponentVersion(QString::fromLatin1(uid)).isEmpty()) {
                loader = QString::fromLatin1(name);
                break;
            }
        }
    }
    if (!version.isEmpty() && !loader.isEmpty())
        return { version, loader };

    static QHash<QString, QPair<QString, QString>> cache;
    const QString root = minecraft->instanceRoot();
    if (cache.contains(root))
        return cache.value(root);

    QPair<QString, QString> result{ version, loader };
    QFile file(root + QStringLiteral("/mmc-pack.json"));
    if (file.open(QIODevice::ReadOnly)) {
        const QJsonArray components = QJsonDocument::fromJson(file.readAll()).object().value("components").toArray();
        for (const QJsonValue& value : components) {
            const QJsonObject component = value.toObject();
            const QString uid = component.value("uid").toString();
            if (uid == QStringLiteral("net.minecraft") && result.first.isEmpty())
                result.first = component.value("version").toString();
            for (const auto& [loaderUid, name] : kLoaders) {
                if (uid == QString::fromLatin1(loaderUid) && result.second.isEmpty())
                    result.second = QString::fromLatin1(name);
            }
        }
    }
    cache.insert(root, result);
    return result;
}

// Card artwork from the Modrinth gallery for managed Modrinth packs.
// The stretched pack icon is only ~96px and looks blurry full-card, so
// fetch the project's featured gallery image instead. Downloads are
// async (painting never blocks and never touches the network more than
// once per project per session) and the image is cached on disk under
// cache/ModrinthArt/<project id>, so later launches show it instantly
// and offline. Any failure (no gallery, no network, not a Modrinth
// pack) simply leaves the icon fallback in place.
class ModrinthArtCache : public QObject {
   public:
    explicit ModrinthArtCache(QObject* parent) : QObject(parent) {}

    static ModrinthArtCache* instance()
    {
        static ModrinthArtCache* cache = APPLICATION ? new ModrinthArtCache(APPLICATION) : nullptr;
        return cache;
    }

    // Ready artwork for the instance, or a null pixmap while it is
    // still downloading / unavailable. `view` is repainted once the
    // artwork arrives.
    QPixmap artFor(BaseInstance* instance, QWidget* view)
    {
        if (!instance || instance->getManagedPackType() != QStringLiteral("modrinth"))
            return {};
        const QString projectId = instance->getManagedPackID();
        // Modrinth ids are alphanumeric; anything else is not trusted
        // as a cache file name either.
        if (projectId.isEmpty() || projectId.contains(QRegularExpression(QStringLiteral("[^A-Za-z0-9]"))))
            return {};
        QWidget* viewport = view;
        if (auto* scrollArea = qobject_cast<QAbstractScrollArea*>(view))
            viewport = scrollArea->viewport();
        if (viewport && !m_views.contains(viewport))
            m_views.append(viewport);
        if (auto it = m_art.constFind(projectId); it != m_art.constEnd())
            return it.value();
        if (m_pending.contains(projectId) || m_failed.contains(projectId))
            return {};

        // Disk cache first: no network at all on repeat launches.
        QPixmap cached(cachePath(projectId));
        if (!cached.isNull()) {
            m_art.insert(projectId, scaled(cached));
            return m_art.value(projectId);
        }
        fetchGallery(projectId);
        return {};
    }

   private:
    static QString cachePath(const QString& projectId)
    {
        return APPLICATION->dataRoot() + QStringLiteral("/cache/ModrinthArt/") + projectId;
    }

    static QPixmap scaled(const QPixmap& pixmap)
    {
        // Gallery images are small, but cap memory just in case a pack
        // uploaded a huge banner.
        if (pixmap.width() > 1024)
            return pixmap.scaledToWidth(1024, Qt::SmoothTransformation);
        return pixmap;
    }

    void fail(const QString& projectId)
    {
        m_pending.remove(projectId);
        m_failed.insert(projectId);
    }

    void fetchGallery(const QString& projectId)
    {
        m_pending.insert(projectId);
        auto [action, response] =
            Net::ApiDownload::makeByteArray(QUrl(BuildConfig.MODRINTH_PROD_URL + QStringLiteral("/project/") + projectId));
        auto* job = new NetJob(QStringLiteral("Modrinth gallery %1").arg(projectId), APPLICATION->network());
        job->setAskRetry(false);
        job->addNetAction(action);
        connect(job, &NetJob::succeeded, this, [this, job, projectId, response] {
            job->deleteLater();
            const QJsonArray gallery = QJsonDocument::fromJson(*response).object().value("gallery").toArray();
            QString url;
            for (const QJsonValue& value : gallery) {
                const QJsonObject image = value.toObject();
                if (url.isEmpty())
                    url = image.value("url").toString();
                if (image.value("featured").toBool()) {
                    url = image.value("url").toString();
                    break;
                }
            }
            if (url.isEmpty())
                fail(projectId);
            else
                fetchImage(projectId, QUrl(url));
        });
        connect(job, &NetJob::failed, this, [this, job, projectId] {
            job->deleteLater();
            fail(projectId);
        });
        QMetaObject::invokeMethod(job, &NetJob::start, Qt::QueuedConnection);
    }

    void fetchImage(const QString& projectId, const QUrl& url)
    {
        auto [action, response] = Net::ApiDownload::makeByteArray(url);
        auto* job = new NetJob(QStringLiteral("Modrinth art %1").arg(projectId), APPLICATION->network());
        job->setAskRetry(false);
        job->addNetAction(action);
        connect(job, &NetJob::succeeded, this, [this, job, projectId, response] {
            job->deleteLater();
            QPixmap pixmap;
            if (!pixmap.loadFromData(*response)) {
                fail(projectId);
                return;
            }
            QDir().mkpath(QFileInfo(cachePath(projectId)).absolutePath());
            QSaveFile file(cachePath(projectId));
            if (file.open(QIODevice::WriteOnly)) {
                file.write(*response);
                file.commit();
            }
            m_pending.remove(projectId);
            m_art.insert(projectId, scaled(pixmap));
            for (const QPointer<QWidget>& view : m_views)
                if (view)
                    view->update();
        });
        connect(job, &NetJob::failed, this, [this, job, projectId] {
            job->deleteLater();
            fail(projectId);
        });
        QMetaObject::invokeMethod(job, &NetJob::start, Qt::QueuedConnection);
    }

    QHash<QString, QPixmap> m_art;
    QSet<QString> m_pending;
    QSet<QString> m_failed;
    QList<QPointer<QWidget>> m_views;
};

// Progressive frosted-glass strip for the card's lower plate: the blur
// strength grows smoothly from the top of the strip to the bottom of
// the card — nearly sharp where it starts, strongly blurred under the
// name and tag. Several blur levels of the artwork (downscale /
// upscale round trips, smooth interpolation does the averaging) are
// blended row by row, each row mixing the two nearest levels, so the
// strength itself is a gradient rather than an alpha fade between a
// sharp image and one fixed blur. Done once per artwork + card size
// and cached, so scrolling and resizing only draw a ready pixmap.
QPixmap frostedPlateStrip(const QPixmap& artwork, const QSize& cardSize, int stripHeight)
{
    static QHash<QString, QPixmap> cache;
    const QString key = QStringLiteral("%1:%2x%3:%4")
                            .arg(artwork.cacheKey())
                            .arg(cardSize.width())
                            .arg(cardSize.height())
                            .arg(stripHeight);
    if (auto it = cache.constFind(key); it != cache.constEnd())
        return it.value();
    if (cache.size() > 64)
        cache.clear();

    // Whole card, centre-cropped exactly like the sharp draw, so the
    // top rows of the strip (no blur yet) match the artwork under it.
    QImage card(cardSize, QImage::Format_ARGB32_Premultiplied);
    card.fill(Qt::transparent);
    {
        QPainter p(&card);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        const QSizeF scaled = QSizeF(artwork.size()).scaled(QSizeF(cardSize), Qt::KeepAspectRatioByExpanding);
        const QRectF target(QPointF(cardSize.width() / 2.0 - scaled.width() / 2,
                                    cardSize.height() / 2.0 - scaled.height() / 2),
                            scaled);
        p.drawPixmap(target, artwork, QRectF(artwork.rect()));
    }

    // Blur levels from sharp to strong, cropped to the strip.
    const int divisors[] = { 1, 2, 3, 5, 8, 12 };
    constexpr int levelCount = int(sizeof(divisors) / sizeof(divisors[0]));
    QVector<QImage> levels;
    levels.reserve(levelCount);
    for (int divisor : divisors) {
        QImage level = card;
        if (divisor > 1) {
            const QSize smallSize(qMax(4, cardSize.width() / divisor), qMax(4, cardSize.height() / divisor));
            level = card.scaled(smallSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                        .scaled(cardSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
            // A second, gentler round trip melts any blockiness.
            level = level.scaled(smallSize * 2, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                        .scaled(cardSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        }
        levels.append(level.copy(0, cardSize.height() - stripHeight, cardSize.width(), stripHeight)
                          .convertToFormat(QImage::Format_ARGB32_Premultiplied));
    }

    // Row by row: the eased position picks where between the sharp and
    // the strongest level this row sits, so blur deepens gradually all
    // the way down instead of switching on at an edge.
    QImage strip(cardSize.width(), stripHeight, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < stripHeight; ++y) {
        const qreal t = stripHeight > 1 ? qreal(y) / qreal(stripHeight - 1) : 1.0;
        const qreal pos = qPow(t, 1.3) * (levelCount - 1);
        const int lo = qMin(int(pos), levelCount - 1);
        const int hi = qMin(lo + 1, levelCount - 1);
        const qreal frac = pos - lo;
        const auto* loLine = reinterpret_cast<const QRgb*>(levels.at(lo).constScanLine(y));
        const auto* hiLine = reinterpret_cast<const QRgb*>(levels.at(hi).constScanLine(y));
        auto* outLine = reinterpret_cast<QRgb*>(strip.scanLine(y));
        for (int x = 0; x < cardSize.width(); ++x) {
            const QRgb a = loLine[x];
            const QRgb b = hiLine[x];
            outLine[x] = qRgba(qRound(qRed(a) + (qRed(b) - qRed(a)) * frac),
                               qRound(qGreen(a) + (qGreen(b) - qGreen(a)) * frac),
                               qRound(qBlue(a) + (qBlue(b) - qBlue(a)) * frac),
                               qRound(qAlpha(a) + (qAlpha(b) - qAlpha(a)) * frac));
        }
    }

    QPixmap result = QPixmap::fromImage(strip);
    cache.insert(key, result);
    return result;
}
}  // namespace

void ListViewDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const
{
    QStyleOptionViewItem opt = option;
    initStyleOption(&opt, index);

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setRenderHint(QPainter::SmoothPixmapTransform, true);

    const qreal s = FrendsScale::factor(opt.widget);
    const bool selected = opt.state & QStyle::State_Selected;
    const bool hovered = opt.state & QStyle::State_MouseOver;
    const auto& theme = FrendsTheme::colors();

    QIcon::Mode mode = QIcon::Normal;
    if (!(opt.state & QStyle::State_Enabled))
        mode = QIcon::Disabled;
    QIcon::State iconState = opt.state & QStyle::State_Open ? QIcon::On : QIcon::Off;

    // Big card from the redesign mockup, refined per feedback: the
    // instance artwork runs the full height of the card, and the name,
    // version line and loader tag sit on a translucent grey plate over
    // its lower part.
    const QRectF card = QRectF(opt.rect);
    const qreal radius = 16 * s;
    QPainterPath plate;
    plate.addRoundedRect(card, radius, radius);
    painter->setClipPath(plate);

    // Body behind the artwork (visible only when an icon is missing).
    QLinearGradient fill(card.topLeft(), card.bottomLeft());
    fill.setColorAt(0.0, theme.tile.lighter(hovered ? 135 : 118));
    fill.setColorAt(1.0, theme.tile);
    painter->fillPath(plate, fill);

    // Artwork over the whole card, centre-cropped, right down to the
    // bottom edge: the Modrinth gallery art when the pack has one,
    // otherwise the instance icon stretched as before.
    QPixmap pixmap;
    if (auto* artCache = ModrinthArtCache::instance()) {
        auto* instance = static_cast<BaseInstance*>(index.data(InstanceList::InstancePointerRole).value<void*>());
        pixmap = artCache->artFor(instance, const_cast<QWidget*>(opt.widget));
    }
    if (pixmap.isNull())
        pixmap = opt.icon.pixmap(QSize(512, 512), mode, iconState);
    if (!pixmap.isNull()) {
        const QSizeF scaled = QSizeF(pixmap.size()).scaled(card.size(), Qt::KeepAspectRatioByExpanding);
        QRectF target(QPointF(card.center().x() - scaled.width() / 2, card.center().y() - scaled.height() / 2), scaled);
        painter->drawPixmap(target, pixmap, QRectF(pixmap.rect()));
    }

    // On narrow cards the plate contents shrink a little instead of
    // running into each other: smaller side padding and button text.
    const bool narrowCard = card.width() < 235 * s;
    const qreal pad = (narrowCard ? 12 : 16) * s;

    // Translucent grey plate carrying the text, like frosted glass over
    // the artwork: the blur under it deepens smoothly from nearly
    // sharp at the top of the strip to strong at the bottom of the
    // card, and the grey tint fades in along the same gradient, so
    // there is no visible edge where the plate begins.
    const qreal plateHeight = 98 * s;
    const qreal blurHeight = 150 * s;
    const QRectF textPlate(card.left(), card.bottom() - plateHeight, card.width(), plateHeight);
    const QRectF blurZone(card.left(), card.bottom() - blurHeight, card.width(), blurHeight);
    if (!pixmap.isNull()) {
        const QPixmap strip = frostedPlateStrip(pixmap, card.size().toSize(), qRound(blurHeight));
        painter->drawPixmap(blurZone.topLeft(), strip);
    }
    QLinearGradient plateFill(blurZone.topLeft(), card.bottomLeft());
    plateFill.setColorAt(0.0, QColor(56, 59, 67, 0));
    plateFill.setColorAt(0.35, QColor(56, 59, 67, 72));
    plateFill.setColorAt(0.65, QColor(48, 51, 59, 122));
    plateFill.setColorAt(1.0, QColor(38, 40, 47, 172));
    painter->fillRect(blurZone, plateFill);

    // Version and loader first: the bottom row layout below needs the
    // tag text before anything on the plate is drawn.
    QString version, loader;
    if (auto* instance = static_cast<BaseInstance*>(index.data(InstanceList::InstancePointerRole).value<void*>())) {
        if (auto* minecraft = dynamic_cast<MinecraftInstance*>(instance))
            std::tie(version, loader) = versionAndLoader(minecraft);
    }

    // Bottom row layout, worked out before drawing so the loader tag
    // and the "Выбрать" button can never overlap: the button keeps its
    // full label, the tag gets whatever room is left beside it (with a
    // clear gap), is elided if that room is tight, and is dropped
    // entirely on very narrow cards — the loader is already named in
    // the version line above.
    const QString buttonText = selected ? tr("✓ Выбрана") : tr("Выбрать");
    QFont buttonFont = opt.font;
    buttonFont.setPixelSize(qMax(11, int(qRound((narrowCard ? 12 : 13) * s))));
    buttonFont.setBold(true);
    const qreal buttonHeight = 32 * s;
    const qreal buttonWidth =
        qMin(QFontMetrics(buttonFont).horizontalAdvance(buttonText) + (narrowCard ? 24 : 30) * s, card.width() - pad * 2);
    const QRectF buttonRect(card.right() - pad - buttonWidth, card.bottom() - 14 * s - buttonHeight, buttonWidth, buttonHeight);

    const QString tag = loader.isEmpty() ? tr("Ванильная") : loader;
    QFont tagFont = opt.font;
    tagFont.setPixelSize(qMax(9, int(qRound(11 * s))));
    tagFont.setBold(true);
    const qreal rowGap = 12 * s;
    const qreal tagRoom = buttonRect.left() - rowGap - (card.left() + pad);
    const qreal tagWidth = qMin(QFontMetrics(tagFont).horizontalAdvance(tag) + 20 * s, tagRoom);
    const qreal tagHeight = 24 * s;
    const QRectF tagRect(card.left() + pad, buttonRect.bottom() - tagHeight, tagWidth, tagHeight);
    const bool showTag = tagWidth >= 40 * s;

    // Name, full width so it is not elided to "Fabulously O...". It
    // sits above the button, so it never runs under it.
    QFont nameFont = opt.font;
    nameFont.setPixelSize(qMax(13, int(qRound(17 * s))));
    nameFont.setBold(true);
    painter->setFont(nameFont);
    painter->setPen(Qt::white);
    const QRectF nameRect(card.left() + pad, textPlate.top() + 8 * s, card.width() - pad * 2, 24 * s);
    const QString name = QFontMetrics(nameFont).elidedText(opt.text, Qt::ElideRight, int(nameRect.width()));
    painter->drawText(nameRect, Qt::AlignLeft | Qt::AlignVCenter, name);

    // Version line: "1.21.1 • Fabric". It ends exactly where the
    // button's row begins, so it can use the full card width without
    // sliding underneath the button.
    QStringList parts;
    if (!version.isEmpty())
        parts << version;
    if (!loader.isEmpty())
        parts << loader;
    QFont subFont = opt.font;
    subFont.setPixelSize(qMax(10, int(qRound(12.5 * s))));
    painter->setFont(subFont);
    painter->setPen(QColor(216, 219, 226));
    const QRectF subRect(card.left() + pad, nameRect.bottom() + 2 * s, card.width() - pad * 2, 18 * s);
    const QString subText =
        QFontMetrics(subFont).elidedText(parts.join(QStringLiteral("  •  ")), Qt::ElideRight, int(subRect.width()));
    painter->drawText(subRect, Qt::AlignLeft | Qt::AlignVCenter, subText);

    // Loader tag chip, yellow when the card is selected, bottom-aligned
    // with the button and clear of it by the gap reserved above.
    painter->setFont(tagFont);
    if (showTag && tagRect.bottom() < card.bottom() - 6 * s) {
        QLinearGradient tagFill(tagRect.topLeft(), tagRect.bottomLeft());
        if (selected) {
            tagFill.setColorAt(0.0, theme.navActiveTop);
            tagFill.setColorAt(1.0, theme.navActiveBottom);
            painter->setPen(theme.textOnAccent);
        } else {
            tagFill.setColorAt(0.0, QColor(255, 255, 255, 46));
            tagFill.setColorAt(1.0, QColor(255, 255, 255, 30));
            painter->setPen(Qt::white);
        }
        painter->setBrush(tagFill);
        painter->drawRoundedRect(tagRect, tagRect.height() / 2, tagRect.height() / 2);
        const QString tagText = QFontMetrics(tagFont).elidedText(tag, Qt::ElideRight, int(tagRect.width() - 14 * s));
        painter->drawText(tagRect, Qt::AlignCenter, tagText);
    }

    // "Выбрать" button on the frosted plate, bottom right next to the
    // loader tag. It is drawn by the delegate; clicking it selects the
    // instance through InstanceView's normal card click handling (the
    // whole card is clickable), so the bottom bar updates and double
    // click / context menu keep working as before. The selected card
    // shows a yellow "Выбрана" instead.
    {
        painter->setFont(buttonFont);
        QLinearGradient buttonFill(buttonRect.topLeft(), buttonRect.bottomLeft());
        if (selected) {
            buttonFill.setColorAt(0.0, theme.navActiveTop);
            buttonFill.setColorAt(1.0, theme.navActiveBottom);
            painter->setPen(Qt::NoPen);
            painter->setBrush(buttonFill);
            painter->drawRoundedRect(buttonRect, buttonHeight / 2, buttonHeight / 2);
            painter->setPen(theme.textOnAccent);
        } else {
            // Frosted glass: translucent white over the blur, brighter
            // while the card is hovered, with a soft light outline.
            buttonFill.setColorAt(0.0, QColor(255, 255, 255, hovered ? 84 : 56));
            buttonFill.setColorAt(1.0, QColor(255, 255, 255, hovered ? 60 : 38));
            painter->setBrush(buttonFill);
            painter->setPen(QPen(QColor(255, 255, 255, hovered ? 150 : 105), 1));
            painter->drawRoundedRect(buttonRect, buttonHeight / 2, buttonHeight / 2);
            painter->setPen(Qt::white);
        }
        painter->drawText(buttonRect, Qt::AlignCenter, buttonText);
    }

    painter->setClipping(false);

    // Outline last: yellow accent on the selected card.
    painter->setBrush(Qt::NoBrush);
    if (selected)
        painter->setPen(QPen(theme.navActiveTop, qMax(2.0, 2.5 * s)));
    else
        painter->setPen(QPen(theme.tileBorder, 1));
    painter->drawRoundedRect(card.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);

    auto instance = static_cast<BaseInstance*>(index.data(InstanceList::InstancePointerRole).value<void*>());
    if (instance) {
        painter->save();
        painter->setClipPath(plate);
        drawBadges(painter, opt, instance, mode, iconState);
        painter->restore();
    }

    // Downloading or launching: a line creeps along the bottom edge.
    const int progressMax = index.data(InstanceViewRoles::ProgressMaximumRole).toInt();
    const int progressValue = index.data(InstanceViewRoles::ProgressValueRole).toInt();
    if (progressMax > 0 && progressValue < progressMax) {
        const qreal ratio = qreal(progressValue) / qreal(progressMax);
        const QRectF track(card.left(), card.bottom() - 4 * s, card.width(), 4 * s);
        painter->setPen(Qt::NoPen);
        painter->setBrush(theme.tileBorder);
        painter->drawRect(track);
        painter->setBrush(theme.navActiveTop);
        painter->drawRect(QRectF(track.left(), track.top(), track.width() * ratio, track.height()));
    }

    painter->restore();
}

QSize ListViewDelegate::sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const
{
    Q_UNUSED(index);
    int width = 260;
    if (auto* view = qobject_cast<const InstanceView*>(option.widget))
        width = view->cardWidth();
    return QSize(width, qRound(width * 0.95));
}

class NoReturnTextEdit : public QTextEdit {
    Q_OBJECT
   public:
    explicit NoReturnTextEdit(QWidget* parent) : QTextEdit(parent)
    {
        setTextInteractionFlags(Qt::TextEditorInteraction);
        setHorizontalScrollBarPolicy(Qt::ScrollBarPolicy::ScrollBarAlwaysOff);
        setVerticalScrollBarPolicy(Qt::ScrollBarPolicy::ScrollBarAlwaysOff);
    }
    bool event(QEvent* event) override
    {
        auto eventType = event->type();
        if (eventType == QEvent::KeyPress || eventType == QEvent::KeyRelease) {
            QKeyEvent* keyEvent = static_cast<QKeyEvent*>(event);
            auto key = keyEvent->key();
            if ((key == Qt::Key_Return || key == Qt::Key_Enter) && eventType == QEvent::KeyPress) {
                emit editingDone();
                return true;
            }
            if (key == Qt::Key_Tab) {
                return true;
            }
        }
        return QTextEdit::event(event);
    }
   signals:
    void editingDone();
};

void ListViewDelegate::updateEditorGeometry(QWidget* editor,
                                            const QStyleOptionViewItem& option,
                                            [[maybe_unused]] const QModelIndex& index) const
{
    const int iconSize = int(option.rect.height() * 0.55);
    QRect textRect = option.rect;
    // QStyle *style = option.widget ? option.widget->style() : QApplication::style();
    textRect.adjust(0, iconSize + 5, 0, 0);
    editor->setGeometry(textRect);
}

void ListViewDelegate::setEditorData(QWidget* editor, const QModelIndex& index) const
{
    auto text = index.data(Qt::EditRole).toString();
    QTextEdit* realEditor = qobject_cast<NoReturnTextEdit*>(editor);
    realEditor->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
    realEditor->append(text);
    realEditor->selectAll();
    realEditor->document()->clearUndoRedoStacks();
}

void ListViewDelegate::setModelData(QWidget* editor, QAbstractItemModel* model, const QModelIndex& index) const
{
    QTextEdit* realEditor = qobject_cast<NoReturnTextEdit*>(editor);
    QString text = realEditor->toPlainText();
    text.replace(QChar('\n'), QChar(' '));
    text = text.trimmed();
    // Prevent instance names longer than 128 chars
    text.truncate(128);
    if (text.size() != 0) {
        emit textChanged(model->data(index).toString(), text);
        model->setData(index, text);
    }
}

QWidget* ListViewDelegate::createEditor(QWidget* parent,
                                        [[maybe_unused]] const QStyleOptionViewItem& option,
                                        [[maybe_unused]] const QModelIndex& index) const
{
    auto editor = new NoReturnTextEdit(parent);
    connect(editor, &NoReturnTextEdit::editingDone, this, &ListViewDelegate::editingDone);
    return editor;
}

void ListViewDelegate::editingDone()
{
    NoReturnTextEdit* editor = qobject_cast<NoReturnTextEdit*>(sender());
    emit commitData(editor);
    emit closeEditor(editor);
}

#include "InstanceDelegate.moc"
