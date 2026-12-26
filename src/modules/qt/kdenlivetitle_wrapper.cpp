/*
 * kdenlivetitle_wrapper.cpp -- kdenlivetitle wrapper
 * Copyright (c) 2009 Marco Gittler <g.marco@freenet.de>
 * Copyright (c) 2009 Jean-Baptiste Mardelle <jb@kdenlive.org>
 * Copyright (c) 2025-2026 Meltytech, LLC
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */

#include "kdenlivetitle_wrapper.h"
#include "kdenlivegraphics.h"
#include "richtextanimation.h"
#include "richtextgradient.h"
#include "richtextspacing.h"
#include "typewriter.h"
#include <cstring>

#include "../placebo/compose_api.h"
#include "common.h"

#include <algorithm>
#include <math.h>
#include <numeric>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QGraphicsScene>
#include <QGraphicsSvgItem>
#include <QGraphicsTextItem>
#include <QImage>
#include <QMutex>
#include <QPainter>
#include <QString>
#include <QStyleOptionGraphicsItem>
#include <QSvgRenderer>
#include <QTextBlockFormat>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextOption>
#include <QVarLengthArray>

#include <framework/mlt_log.h>
#include <QColor>
#include <QDomElement>
#include <QRectF>
#include <QWidget>

#include <QGraphicsBlurEffect>
#include <QGraphicsDropShadowEffect>
#include <QGraphicsEffect>

#include <memory>

Q_DECLARE_METATYPE(QTextCursor);
Q_DECLARE_METATYPE(std::shared_ptr<TypeWriter>);

// Private Constants
static const double PI = 3.14159265358979323846;
static QMutex f_mutex;

class ImageItem : public QGraphicsItem
{
public:
    ImageItem(QImage img) { m_img = img; }

    virtual QRectF boundingRect() const { return QRectF(0, 0, m_img.width(), m_img.height()); }

    virtual void paint(QPainter *painter, const QStyleOptionGraphicsItem * /*option*/, QWidget *)
    {
        painter->setRenderHint(QPainter::SmoothPixmapTransform, true);
        painter->drawImage(QPoint(), m_img);
    }

private:
    QImage m_img;
};

// Run a function for each of a number of jobs, on several threads. The threads
// belong to MLT, and a title may be drawn from one of them, so a few jobs or a
// call from within a job run here.
template<typename Function>
static void runJobs(int jobs, const Function &function)
{
    static thread_local bool busy = false;
    if (jobs < 2 || busy) {
        for (int job = 0; job < jobs; job++) {
            function(job);
        }
        return;
    }
    mlt_slices_run_normal(
        jobs,
        [](int, int job, int, void *cookie) {
            const bool outer = busy;
            busy = true;
            (*static_cast<const Function *>(cookie))(job);
            busy = outer;
            return 0;
        },
        const_cast<Function *>(&function));
}

// One direction of the blur: each of the lines of pixels that lie step apart is
// smoothed along its length, and count of them lie across apart.
static void blurLines(
    uchar *first, qsizetype step, int length, qsizetype across, int count, int alpha)
{
    QVarLengthArray<int, 4 * 256> state(4 * count);
    for (int k = 0; k < count; k++) {
        for (int i = 0; i < 4; i++) {
            state[4 * k + i] = first[k * across + i] << 4;
        }
    }
    for (int n = 1; n < length; n++) {
        uchar *p = first + n * step;
        for (int k = 0; k < count; k++, p += across) {
            int *rgba = &state[4 * k];
            for (int i = 0; i < 4; i++) {
                p[i] = (rgba[i] += ((p[i] << 4) - rgba[i]) * alpha / 16) >> 4;
            }
        }
    }
}

void blur(QImage &image, int radius)
{
    int tab[] = {14, 10, 8, 6, 5, 5, 4, 3, 3, 3, 3, 2, 2, 2, 2, 2, 2};
    int alpha = (radius < 1) ? 16 : (radius > 17) ? 1 : tab[radius - 1];

    const int width = image.width();
    const int height = image.height();
    const qsizetype bpl = image.bytesPerLine();
    uchar *bits = image.bits();
    if (!bits) {
        return;
    }
    // Down, right, up and left. Lines do not depend on each other.
    const int columns = 256;
    const int rows = 16;
    const auto vertical = [&](uchar *from, qsizetype step) {
        runJobs((width + columns - 1) / columns, [&](int job) {
            const int x = job * columns;
            blurLines(from + x * 4, step, height, 4, qMin(columns, width - x), alpha);
        });
    };
    const auto horizontal = [&](uchar *from, qsizetype step) {
        runJobs((height + rows - 1) / rows, [&](int job) {
            const int end = qMin((job + 1) * rows, height);
            for (int y = job * rows; y < end; y++) {
                blurLines(from + y * bpl, step, width, 0, 1, alpha);
            }
        });
    };
    vertical(bits, bpl);
    horizontal(bits, 4);
    vertical(bits + (height - 1) * bpl, -bpl);
    horizontal(bits + (width - 1) * 4, -4);
}

// Split a path at every place where the pen is lifted.
static QVector<QPainterPath> subpaths(const QPainterPath &path)
{
    QVector<QPainterPath> result;
    for (int i = 0; i < path.elementCount(); i++) {
        const QPainterPath::Element &e = path.elementAt(i);
        if (e.isMoveTo()) {
            result << QPainterPath(QPointF(e.x, e.y));
        } else if (e.isLineTo()) {
            result.last().lineTo(e.x, e.y);
        } else if (e.isCurveTo() && i + 2 < path.elementCount()) {
            const QPainterPath::Element &c = path.elementAt(i + 1);
            const QPainterPath::Element &end = path.elementAt(i + 2);
            result.last().cubicTo(e.x, e.y, c.x, c.y, end.x, end.y);
            i += 2;
        }
    }
    return result;
}

// Draw the outline and then the inside of some text. Letters that do not touch
// each other are drawn at the same time, which gives the same pixels: the image
// is cut into columns, and nothing crosses from one to the next.
static void paintText(QPainter *painter,
                      const QPainterPath &path,
                      const QPainterPath &outline,
                      const QPen *pen,
                      const QBrush &brush)
{
    struct Part
    {
        QPainterPath path;
        bool isOutline;
        double left;
        double right;
    };
    QImage *image = nullptr;
    QVector<Part> parts;
    const int enough = 8;

    if (painter->device() && painter->device()->devType() == QInternal::Image
        && painter->compositionMode() == QPainter::CompositionMode_SourceOver
        && !painter->hasClipping()) {
        image = static_cast<QImage *>(painter->device());
        const QTransform transform = painter->combinedTransform();
        const double margin = pen ? pen->widthF() : 0;
        const auto add = [&](const QPainterPath &whole, bool isOutline, double extra) {
            const QVector<QPainterPath> all = subpaths(whole);
            for (const QPainterPath &sub : all) {
                const QRectF box = transform.mapRect(
                    sub.controlPointRect().adjusted(-extra, -extra, extra, extra));
                parts << Part{sub, isOutline, floor(box.left()) - 2, ceil(box.right()) + 2};
            }
        };
        if (transform.isAffine() && image->devicePixelRatio() == 1.0) {
            if (pen) {
                add(outline, true, margin);
            }
            add(path, false, 0);
        }
    }

    // Parts that share columns stay together, in the order they came in.
    QVector<int> order(parts.size());
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](int a, int b) {
        return parts[a].left < parts[b].left;
    });
    QVector<QVector<int>> groups;
    double right = 0;
    for (int index : std::as_const(order)) {
        if (groups.isEmpty() || parts[index].left >= right) {
            groups << QVector<int>();
            right = parts[index].right;
        }
        groups.last() << index;
        right = qMax(right, parts[index].right);
    }
    if (groups.size() < 2 || parts.size() < enough) {
        if (pen) {
            painter->strokePath(outline, *pen);
        }
        painter->fillPath(path, brush);
        return;
    }

    uchar *bits = const_cast<uchar *>(image->constBits());
    const QTransform transform = painter->combinedTransform();
    const QPainter::RenderHints hints = painter->renderHints();
    const double opacity = painter->opacity();
    runJobs(groups.size(), [&](int job) {
        QPainterPath inside, around;
        inside.setFillRule(path.fillRule());
        around.setFillRule(outline.fillRule());
        QVector<int> group = groups[job];
        std::sort(group.begin(), group.end());
        for (int index : std::as_const(group)) {
            (parts[index].isOutline ? around : inside).addPath(parts[index].path);
        }
        QImage view(bits, image->width(), image->height(), image->bytesPerLine(), image->format());
        QPainter p(&view);
        p.setRenderHints(p.renderHints(), false);
        p.setRenderHints(hints);
        p.setTransform(transform);
        p.setOpacity(opacity);
        if (pen) {
            p.strokePath(around, *pen);
        }
        p.fillPath(inside, brush);
    });
}

class PlainTextItem : public QGraphicsItem
{
public:
    PlainTextItem(QString text,
                  QFont font,
                  double width,
                  double height,
                  QBrush brush,
                  QColor outlineColor,
                  double outline,
                  int align,
                  int lineSpacing,
                  int tabWidth)
        : m_metrics(QFontMetrics(font))
    {
        m_boundingRect = QRectF(0, 0, width, height);
        m_brush = brush;
        m_outline = outline;
        m_pen = QPen(outlineColor);
        m_pen.setWidthF(outline);
        m_pen.setJoinStyle(Qt::RoundJoin);
        m_font = font;
        m_lineSpacing = lineSpacing + m_metrics.lineSpacing();
        m_align = align;
        m_width = width;
        m_tabWidth = tabWidth;
        updateText(text);
    }

    void updateText(const QString text)
    {
        m_path.clear();
        // Calculate line width
        const QStringList lines = text.split('\n');
        double linePos = m_metrics.ascent();
        foreach (const QString &line, lines) {
            QPainterPath linePath;
            const QStringList tabLines = line.split(QLatin1Char('\t'));
            if (m_tabWidth > 0 && tabLines.count() > 1) {
                qreal pos = 0;
                qreal currentPos = 0;
                for (const QString &tline : tabLines) {
                    QPainterPath tabPath;
                    if (!tline.isEmpty()) {
                        tabPath.addText(pos, linePos, m_font, tline);
                        linePath.addPath(tabPath);
                        currentPos = pos + tabPath.boundingRect().width();
                    } else {
                        // Several chained tabs
                        currentPos = pos + m_tabWidth / 2;
                    }
                    int tabsCount = ceil(currentPos / m_tabWidth);
                    pos = tabsCount * m_tabWidth;
                }
            } else {
                linePath.addText(0, linePos, m_font, line);
            }
            linePos += m_lineSpacing;
            if (m_align == Qt::AlignHCenter) {
                double offset = (m_width - m_metrics.horizontalAdvance(line)) / 2;
                linePath.translate(offset, 0);
            } else if (m_align == Qt::AlignRight) {
                double offset = (m_width - m_metrics.horizontalAdvance(line));
                linePath.translate(offset, 0);
            }
            m_path.addPath(linePath);
        }
        m_path.setFillRule(Qt::WindingFill);
        if (!m_path.isEmpty()) {
            int minWidth = m_path.boundingRect().width();
            int minHeight = m_lineSpacing * lines.size();
            if (m_boundingRect.width() < minWidth) {
                m_boundingRect.setWidth(minWidth);
            }
            if (m_boundingRect.height() < minHeight) {
                m_boundingRect.setHeight(minHeight);
            }
        }
    }

    // Show the text a typewriter has reached. Returns whether it is another one.
    bool typeText(const QString &text)
    {
        if (m_typed && text == m_typedText) {
            return false;
        }
        m_typed = true;
        m_typedText = text;
        updateText(text);
        updateShadows();
        return true;
    }

    virtual QRectF boundingRect() const { return m_boundingRect; }

    virtual void paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *w)
    {
        if (!m_shadow.isNull()) {
            painter->drawImage(m_shadowOffset, m_shadow);
        }
        const bool outlined = m_outline > 0;
        paintText(painter,
                  m_path,
                  outlined ? m_path.simplified() : QPainterPath(),
                  outlined ? &m_pen : nullptr,
                  m_brush);
    }

    void addShadow(QStringList params)
    {
        m_params = params;
        updateShadows();
    }

    void updateShadows()
    {
        if (m_params.count() < 5 || m_params.at(0).toInt() == false) {
            // Invalid or no shadow wanted
            return;
        }
        // Build shadow image
        QColor shadowColor = QColor(m_params.at(1));
        int blurRadius = m_params.at(2).toInt();
        int offsetX = m_params.at(3).toInt();
        int offsetY = m_params.at(4).toInt();
        m_shadow = QImage(m_boundingRect.width() + abs(offsetX) + 4 * blurRadius + 2 * m_outline,
                          m_boundingRect.height() + abs(offsetY) + 4 * blurRadius + 2 * m_outline,
                          QImage::Format_ARGB32_Premultiplied);
        m_shadow.fill(Qt::transparent);
        QPainterPath shadowPath = m_path;
        offsetX -= (2 * blurRadius + m_outline + 1);
        offsetY -= (2 * blurRadius + m_outline + 1);
        m_shadowOffset = QPoint(offsetX, offsetY);
        shadowPath.translate(2 * blurRadius + m_outline + 1, 2 * blurRadius + m_outline + 1);
        QPainter shadowPainter(&m_shadow);
        if (m_outline > 0) {
            QPainterPathStroker strokePath;
            strokePath.setWidth(m_outline);
            strokePath.setJoinStyle(Qt::RoundJoin);
            QPainterPath stroke = strokePath.createStroke(shadowPath);
            shadowPath.addPath(stroke);
        }
        shadowPainter.fillPath(shadowPath, QBrush(shadowColor));
        shadowPainter.end();
        blur(m_shadow, blurRadius);
    }

private:
    QRectF m_boundingRect;
    QImage m_shadow;
    QPoint m_shadowOffset;
    QPainterPath m_path;
    QBrush m_brush;
    QPen m_pen;
    QFont m_font;
    int m_lineSpacing;
    int m_align;
    double m_width;
    int m_tabWidth;
    QFontMetrics m_metrics;
    double m_outline;
    QStringList m_params;
    bool m_typed{false};
    QString m_typedText;
};

QRectF stringToRect(const QString &s)
{
    const QStringList l = s.split(',');
    if (l.size() < 4)
        return QRectF();
    return QRectF(l.at(0).toDouble(), l.at(1).toDouble(), l.at(2).toDouble(), l.at(3).toDouble())
        .normalized();
}

QColor stringToColor(const QString &s)
{
    const QStringList l = s.split(',');
    if (l.size() < 4)
        return QColor();
    return QColor(l.at(0).toInt(), l.at(1).toInt(), l.at(2).toInt(), l.at(3).toInt());
    ;
}
QTransform stringToTransform(const QString &s)
{
    const QStringList l = s.split(',');
    if (l.size() < 9)
        return QTransform();
    return QTransform(l.at(0).toDouble(),
                      l.at(1).toDouble(),
                      l.at(2).toDouble(),
                      l.at(3).toDouble(),
                      l.at(4).toDouble(),
                      l.at(5).toDouble(),
                      l.at(6).toDouble(),
                      l.at(7).toDouble(),
                      l.at(8).toDouble());
}

static void qscene_delete(void *data)
{
    QGraphicsScene *scene = (QGraphicsScene *) data;
    delete scene;
    scene = NULL;
}

void loadFromXml(producer_ktitle self,
                 QGraphicsScene *scene,
                 const char *templateXml,
                 const char *templateText)
{
    scene->clear();
    mlt_producer producer = &self->parent;
    // Rich text: do not retain a stale animation flag after an edit.
    mlt_properties_clear(MLT_PRODUCER_PROPERTIES(producer), "_animated");
    self->has_alpha = true;
    mlt_properties producer_props = MLT_PRODUCER_PROPERTIES(producer);
    QDomDocument doc;
    QString data = QString::fromUtf8(templateXml);
    QString replacementText = QString::fromUtf8(templateText);
    doc.setContent(data);
    QDomElement title = doc.documentElement();

    // Check for invalid title
    if (title.isNull() || title.tagName() != "kdenlivetitle")
        return;

    // Check title locale
    if (title.hasAttribute("LC_NUMERIC")) {
        QString locale = title.attribute("LC_NUMERIC");
        QLocale::setDefault(QLocale(locale));
    }

    int originalWidth;
    int originalHeight;
    if (title.hasAttribute("width")) {
        originalWidth = title.attribute("width").toInt();
        originalHeight = title.attribute("height").toInt();
        scene->setSceneRect(0, 0, originalWidth, originalHeight);
    } else {
        originalWidth = scene->sceneRect().width();
        originalHeight = scene->sceneRect().height();
    }
    if (title.hasAttribute("out")) {
        mlt_properties_set_position(producer_props,
                                    "_animation_out",
                                    title.attribute("out").toDouble());
    } else {
        mlt_properties_set_position(producer_props,
                                    "_animation_out",
                                    mlt_producer_get_out(producer));
    }
    mlt_properties_set_int(producer_props, "meta.media.width", originalWidth);
    mlt_properties_set_int(producer_props, "meta.media.height", originalHeight);
    const QDir rootDir(QFileInfo(mlt_properties_get(producer_props, "resource")).absolutePath());

    QDomNode node;
    QDomNodeList items = title.elementsByTagName("item");
    int itemId = 1;
    for (int i = 0; i < items.count(); i++) {
        QGraphicsItem *gitem = NULL;
        node = items.item(i);
        QDomNamedNodeMap nodeAttributes = node.attributes();
        int zValue = nodeAttributes.namedItem("z-index").nodeValue().toInt();
        if (zValue > -1000) {
            if (nodeAttributes.namedItem("type").nodeValue() == "QGraphicsTextItem") {
                QDomNamedNodeMap txtProperties = node.namedItem("content").attributes();
                QFont font(txtProperties.namedItem("font").nodeValue());
                QDomNode propsNode = txtProperties.namedItem("font-bold");
                if (!propsNode.isNull()) {
                    // Old: Bold/Not bold.
                    font.setBold(propsNode.nodeValue().toInt());
                } else {
                    // New: Font weight (QFont::)
                    font.setWeight(
                        QFont::Weight(txtProperties.namedItem("font-weight").nodeValue().toInt()));
                }
                font.setItalic(txtProperties.namedItem("font-italic").nodeValue().toInt());
                font.setUnderline(txtProperties.namedItem("font-underline").nodeValue().toInt());

                int letterSpacing = txtProperties.namedItem("font-spacing").nodeValue().toInt();
                if (letterSpacing != 0) {
                    font.setLetterSpacing(QFont::AbsoluteSpacing, letterSpacing);
                }
                // Older Kdenlive version did not store pixel size but point size
                if (txtProperties.namedItem("font-pixel-size").isNull()) {
                    QFont f2;
                    f2.setPointSize(txtProperties.namedItem("font-size").nodeValue().toInt());
                    font.setPixelSize(QFontInfo(f2).pixelSize());
                } else {
                    font.setPixelSize(
                        txtProperties.namedItem("font-pixel-size").nodeValue().toInt());
                }
                if (!txtProperties.namedItem("letter-spacing").isNull()) {
                    font.setLetterSpacing(QFont::AbsoluteSpacing,
                                          txtProperties.namedItem("letter-spacing")
                                              .nodeValue()
                                              .toInt());
                }
                QColor col(stringToColor(txtProperties.namedItem("font-color").nodeValue()));
                QDomElement contentElement = node.namedItem("content").toElement();

                // First child is deliberately still the legacy plain-text fallback.
                QString text = contentElement.firstChild().nodeValue();

                QDomElement richTextElement = contentElement.firstChildElement("richtext");
                QString richTextHtml;

                if (!richTextElement.isNull()
                    && richTextElement.attribute("format") == "qt-html-v1") {
                    richTextHtml = richTextElement.text();
                }

                if (!replacementText.isEmpty()) {
                    text = text.replace("%s", replacementText);
                }

                const QStringList typewriterParameters
                    = txtProperties.namedItem("typewriter").nodeValue().split(";");
                const bool typewriterEnabled = !typewriterParameters.isEmpty()
                                               && typewriterParameters.at(0).toInt() != 0;
                const bool automaticTypewriter = typewriterParameters.size() >= 5
                                                 && typewriterParameters.at(1).toInt() > 0
                                                 && typewriterParameters.at(2).toInt() >= 1
                                                 && typewriterParameters.at(2).toInt() <= 3
                                                 && typewriterParameters.at(3).toInt() >= 0;
                // Custom macro scripts and template substitution need an
                // explicit source-to-output mapping. Keep their legacy path.
                const bool useRichText
                    = !richTextHtml.isEmpty() && replacementText.isEmpty()
                      && !contentElement.hasAttribute("richtext-legacy-replacement")
                      && (!typewriterEnabled || automaticTypewriter
                          || contentElement.hasAttribute("richtext-visible-utf16"));
                QColor outlineColor(
                    stringToColor(txtProperties.namedItem("font-outline-color").nodeValue()));

                int align = 1;
                if (txtProperties.namedItem("alignment").isNull() == false) {
                    align = txtProperties.namedItem("alignment").nodeValue().toInt();
                }
                int tabWidth = 0;
                if (txtProperties.namedItem("tab-width").isNull() == false) {
                    tabWidth = txtProperties.namedItem("tab-width").nodeValue().toInt();
                }

                double boxWidth = 0;
                double boxHeight = 0;
                if (txtProperties.namedItem("box-width").isNull()) {
                    // This is an old version title, find out dimensions from QGraphicsTextItem
                    QGraphicsTextItem *txt = scene->addText(text, font);
                    QRectF br = txt->boundingRect();
                    boxWidth = br.width();
                    boxHeight = br.height();
                    scene->removeItem(txt);
                    delete txt;
                } else {
                    boxWidth = txtProperties.namedItem("box-width").nodeValue().toDouble();
                    boxHeight = txtProperties.namedItem("box-height").nodeValue().toDouble();
                }
                QBrush brush;
                if (txtProperties.namedItem("gradient").isNull() == false) {
                    // Calculate gradient
                    QString gradientData = txtProperties.namedItem("gradient").nodeValue();
                    QStringList values = gradientData.split(";");
                    if (values.count() < 5) {
                        // invalid gradient, use default
                        values = QStringList({QStringLiteral("#ff0000"),
                                              QStringLiteral("#2e0046"),
                                              QStringLiteral("0"),
                                              QStringLiteral("100"),
                                              QStringLiteral("90")});
                    }
                    QLinearGradient gr;
                    gr.setColorAt(values.at(2).toDouble() / 100, values.at(0));
                    gr.setColorAt(values.at(3).toDouble() / 100, values.at(1));
                    double angle = values.at(4).toDouble();
                    if (angle <= 90) {
                        gr.setStart(0, 0);
                        gr.setFinalStop(boxWidth * cos(angle * PI / 180),
                                        boxHeight * sin(angle * PI / 180));
                    } else {
                        gr.setStart(boxWidth, 0);
                        gr.setFinalStop(boxWidth + boxWidth * cos(angle * PI / 180),
                                        boxHeight * sin(angle * PI / 180));
                    }
                    brush = QBrush(gr);
                } else {
                    brush = QBrush(col);
                }

                if (useRichText) {
                    // Rich text: QTextDocument performs the same per-character
                    // font/weight/size/colour layout used by Kdenlive's editor.
                    auto *txt = new RichTextReveal::Item();
                    txt->setHtml(richTextHtml);
                    // Rich text: same decoder as the editor.
                    if (!TitlerSpacingV1::restore(contentElement, txt->document())) {
                        qWarning() << "Ignoring invalid title rich-text spacing metadata";
                    }
                    if (!TitlerGradientV1::restore(contentElement, txt->document())) {
                        qWarning() << "Ignoring invalid title rich-text gradient metadata";
                    }
                    txt->document()->setDocumentMargin(0);

                    QTextOption option = txt->document()->defaultTextOption();
                    if (tabWidth > 0) {
                        option.setTabStopDistance(tabWidth);
                    }
                    txt->document()->setDefaultTextOption(option);

                    QTextCursor richCursor(txt->document());
                    richCursor.select(QTextCursor::Document);

                    QTextCharFormat globalFormat;
                    bool hasGlobalFormat = false;

                    // Existing gradient and outline remain object-level for
                    // compatibility, but they no longer replace run fonts.
                    if (!txtProperties.namedItem("gradient").isNull()) {
                        globalFormat.setForeground(brush);
                        hasGlobalFormat = true;
                    }

                    const double outlineWidth
                        = txtProperties.namedItem("font-outline").nodeValue().toDouble();

                    if (!TitlerOutline::restore(contentElement, txt->document())) {
                        qWarning() << "Ignoring invalid title rich-text outline metadata";
                    }
                    txt->setOutline(outlineWidth, outlineColor);

                    if (hasGlobalFormat) {
                        richCursor.mergeCharFormat(globalFormat);
                    }

                    QTextBlockFormat blockFormat;
                    bool hasBlockFormat = false;

                    if (!txtProperties.namedItem("alignment").isNull()) {
                        blockFormat.setAlignment(Qt::Alignment(align));
                        hasBlockFormat = true;
                    }

                    if (!txtProperties.namedItem("line-spacing").isNull()) {
                        blockFormat.setLineHeight(txtProperties.namedItem("line-spacing")
                                                      .nodeValue()
                                                      .toInt(),
                                                  QTextBlockFormat::LineDistanceHeight);
                        hasBlockFormat = true;
                    }

                    if (hasBlockFormat) {
                        richCursor.mergeBlockFormat(blockFormat);
                    }

                    if (!txtProperties.namedItem("preferred-width").isNull()) {
                        txt->setTextWidth(
                            txtProperties.namedItem("preferred-width").nodeValue().toInt());
                    } else if (boxWidth > 0) {
                        txt->setTextWidth(boxWidth);
                    }

                    // Selective brushes use the final laid-out glyph positions. A
                    // legacy object gradient retains precedence over run metadata.
                    if (txtProperties.namedItem("gradient").isNull()) {
                        TitlerGradientV1::applyBrushes(txt->document(),
                                                       int(boxWidth),
                                                       int(boxHeight));
                    }

                    if (!TitlerShadowV1::restore(contentElement, txt->document())) {
                        qWarning() << "Ignoring invalid title rich-text shadow metadata";
                    }
                    if (!txtProperties.namedItem("shadow").isNull()) {
                        const QStringList values
                            = txtProperties.namedItem("shadow").nodeValue().split(";");

                        if (values.count() >= 5) {
                            txt->setShadowFallback({values.at(0).toInt() != 0,
                                                    QColor(values.at(1)),
                                                    values.at(2).toInt(),
                                                    values.at(3).toInt(),
                                                    values.at(4).toInt()});
                            if (values.at(0).toInt() != 0
                                && !TitlerShadowV1::hasOverrides(txt->document())) {
                                auto *shadow = new QGraphicsDropShadowEffect();
                                shadow->setColor(QColor(values.at(1)));
                                shadow->setBlurRadius(values.at(2).toDouble());
                                shadow->setOffset(values.at(3).toDouble(), values.at(4).toDouble());
                                txt->setGraphicsEffect(shadow);
                            }
                        }
                    }

                    // Rich text: preserve the rich document and only
                    // change which characters are painted for this frame.
                    const bool external = contentElement.hasAttribute("richtext-visible-utf16");
                    txt->configure(typewriterParameters, external);
                    if (external) {
                        bool ok = false;
                        const int visible
                            = contentElement.attribute("richtext-visible-utf16").toInt(&ok);
                        txt->setVisibleCharacters(ok ? visible : 0);
                    }
                    if (txt->animated()) {
                        mlt_properties_set_int(producer_props, "_animated", 1);
                    }
                    scene->addItem(txt);
                    gitem = txt;
                } else if (txtProperties.namedItem("compatibility").isNull()) {
                    // Workaround Qt5 crash in threaded drawing of QGraphicsTextItem, paint by ourselves
                    PlainTextItem *txt = new PlainTextItem(
                        text,
                        font,
                        boxWidth,
                        boxHeight,
                        brush,
                        outlineColor,
                        txtProperties.namedItem("font-outline").nodeValue().toDouble(),
                        align,
                        txtProperties.namedItem("line-spacing").nodeValue().toInt(),
                        tabWidth);
                    if (txtProperties.namedItem("shadow").isNull() == false) {
                        const QStringList values
                            = txtProperties.namedItem("shadow").nodeValue().split(";");
                        txt->addShadow(values);
                    }
                    if (!txtProperties.namedItem("typewriter").isNull()) {
                        // typewriter effect

                        const QStringList values
                            = txtProperties.namedItem("typewriter").nodeValue().split(";");
                        const bool enabled = !values.isEmpty() && values.at(0).toInt() != 0;

                        if (enabled && values.count() >= 5) {
                            mlt_properties_set_int(producer_props, "_animated", 1);
                            std::shared_ptr<TypeWriter> tw(new TypeWriter());
                            tw->setFrameStep(values.at(1).toInt());
                            int macro = values.at(2).toInt();
                            tw->setStepSigma(values.at(3).toInt());
                            tw->setStepSeed(values.at(4).toInt());
                            QString pattern;
                            if (macro) {
                                char c = 0;
                                switch (macro) {
                                case 1:
                                    c = 'c';
                                    break;
                                case 2:
                                    c = 'w';
                                    break;
                                case 3:
                                    c = 'l';
                                    break;
                                default:
                                    break;
                                }
                                pattern = QStringLiteral(":%1{%2}").arg(c).arg(text);
                            } else {
                                pattern = text;
                            }

                            tw->setPattern(pattern.toStdString());
                            tw->parse();
                            tw->printParseResult();
                            scene->setProperty(QString::number(itemId).toLatin1(),
                                               QVariant::fromValue<std::shared_ptr<TypeWriter>>(tw));
                            txt->setData(0, itemId);
                            itemId++;
                        } else {
                            txt->setData(0, QVariant());
                        }
                    }
                    scene->addItem(txt);
                    gitem = txt;
                } else {
                    QGraphicsTextItem *txt = scene->addText(text, font);
                    gitem = txt;
                    if (txtProperties.namedItem("font-outline").nodeValue().toDouble() > 0.0) {
                        QTextDocument *doc = txt->document();
                        // Make sure some that the text item does not request refresh by itself
                        doc->blockSignals(true);
                        QTextCursor cursor(doc);
                        cursor.select(QTextCursor::Document);
                        QTextCharFormat format;
                        format.setTextOutline(
                            QPen(QColor(stringToColor(
                                     txtProperties.namedItem("font-outline-color").nodeValue())),
                                 txtProperties.namedItem("font-outline").nodeValue().toDouble(),
                                 Qt::SolidLine,
                                 Qt::RoundCap,
                                 Qt::RoundJoin));
                        format.setForeground(QBrush(col));
                        cursor.mergeCharFormat(format);
                    } else {
                        txt->setDefaultTextColor(col);
                    }

                    // Effects
                    if (!txtProperties.namedItem("typewriter").isNull()) {
                        // typewriter effect
                        mlt_properties_set_int(producer_props, "_animated", 1);
                        const QStringList effetData
                            = {"typewriter",
                               text,
                               txtProperties.namedItem("typewriter").nodeValue()};
                        txt->setData(0, effetData);
                        if (!txtProperties.namedItem("textwidth").isNull())
                            txt->setData(1, txtProperties.namedItem("textwidth").nodeValue());
                    }

                    if (txtProperties.namedItem("alignment").isNull() == false) {
                        txt->setTextWidth(txt->boundingRect().width());
                        QTextOption opt = txt->document()->defaultTextOption();
                        opt.setAlignment(
                            (Qt::Alignment) txtProperties.namedItem("alignment").nodeValue().toInt());
                        txt->document()->setDefaultTextOption(opt);
                    }
                    if (!txtProperties.namedItem("kdenlive-axis-x-inverted").isNull()) {
                        //txt->setData(OriginXLeft, txtProperties.namedItem("kdenlive-axis-x-inverted").nodeValue().toInt());
                    }
                    if (!txtProperties.namedItem("kdenlive-axis-y-inverted").isNull()) {
                        //txt->setData(OriginYTop, txtProperties.namedItem("kdenlive-axis-y-inverted").nodeValue().toInt());
                    }
                    if (!txtProperties.namedItem("preferred-width").isNull()) {
                        txt->setTextWidth(
                            txtProperties.namedItem("preferred-width").nodeValue().toInt());
                    }
                }
            } else if (nodeAttributes.namedItem("type").nodeValue() == "QGraphicsRectItem"
                       || nodeAttributes.namedItem("type").nodeValue() == "QGraphicsEllipseItem") {
                QDomNamedNodeMap rectProperties = node.namedItem("content").attributes();
                QRectF rect = stringToRect(rectProperties.namedItem("rect").nodeValue());
                QString pen_str = rectProperties.namedItem("pencolor").nodeValue();
                double penwidth = rectProperties.namedItem("penwidth").nodeValue().toDouble();
                double cornerRadius
                    = rectProperties.namedItem("cornerRadius").nodeValue().toDouble();
                QBrush brush;
                if (!rectProperties.namedItem("gradient").isNull()) {
                    // Calculate gradient
                    QString gradientData = rectProperties.namedItem("gradient").nodeValue();
                    QStringList values = gradientData.split(";");
                    if (values.count() < 5) {
                        // invalid gradient, use default
                        values = QStringList({QStringLiteral("#ff0000"),
                                              QStringLiteral("#2e0046"),
                                              QStringLiteral("0"),
                                              QStringLiteral("100"),
                                              QStringLiteral("90")});
                    }
                    QLinearGradient gr;
                    gr.setColorAt(values.at(2).toDouble() / 100, values.at(0));
                    gr.setColorAt(values.at(3).toDouble() / 100, values.at(1));
                    double angle = values.at(4).toDouble();
                    if (angle <= 90) {
                        gr.setStart(0, 0);
                        gr.setFinalStop(rect.width() * cos(angle * PI / 180),
                                        rect.height() * sin(angle * PI / 180));
                    } else {
                        gr.setStart(rect.width(), 0);
                        gr.setFinalStop(rect.width() + rect.width() * cos(angle * PI / 180),
                                        rect.height() * sin(angle * PI / 180));
                    }
                    brush = QBrush(gr);
                } else {
                    brush = QBrush(
                        stringToColor(rectProperties.namedItem("brushcolor").nodeValue()));
                }
                QPen pen;
                if (penwidth == 0) {
                    pen = QPen(Qt::NoPen);
                } else {
                    pen = QPen(QBrush(stringToColor(pen_str)),
                               penwidth,
                               Qt::SolidLine,
                               Qt::SquareCap,
                               Qt::RoundJoin);
                }
                if (nodeAttributes.namedItem("type").nodeValue() == "QGraphicsEllipseItem") {
                    QGraphicsEllipseItem *ellipse = scene->addEllipse(rect, pen, brush);
                    gitem = ellipse;
                } else {
                    // QGraphicsRectItem
                    KdenliveGraphicsRect *rec
                        = new KdenliveGraphicsRect(rect, brush, pen, cornerRadius);
                    scene->addItem(rec);
                    gitem = rec;
                }
            } else if (nodeAttributes.namedItem("type").nodeValue() == "QGraphicsPixmapItem") {
                const QString base64
                    = items.item(i).namedItem("content").attributes().namedItem("base64").nodeValue();
                QImage img;
                if (!base64.isEmpty()) {
                    img.loadFromData(QByteArray::fromBase64(base64.toLatin1()));
                } else {
                    QString url
                        = node.namedItem("content").attributes().namedItem("url").nodeValue();
                    if (QFileInfo(url).isRelative()) {
                        url = QDir::cleanPath(rootDir.absoluteFilePath(url));
                    }
                    img.load(url);
                }
                ImageItem *rec = new ImageItem(img);
                scene->addItem(rec);
                gitem = rec;
            } else if (nodeAttributes.namedItem("type").nodeValue() == "QGraphicsSvgItem") {
                QString base64
                    = items.item(i).namedItem("content").attributes().namedItem("base64").nodeValue();
                QGraphicsSvgItem *rec = NULL;
                if (!base64.isEmpty()) {
                    rec = new QGraphicsSvgItem();
                    QSvgRenderer *renderer
                        = new QSvgRenderer(QByteArray::fromBase64(base64.toLatin1()), rec);
                    rec->setSharedRenderer(renderer);
                } else {
                    QString url = items.item(i)
                                      .namedItem("content")
                                      .attributes()
                                      .namedItem("url")
                                      .nodeValue();
                    if (QFileInfo(url).isRelative()) {
                        url = QDir::cleanPath(rootDir.absoluteFilePath(url));
                    }
                    rec = new QGraphicsSvgItem(url);
                }
                if (rec) {
                    scene->addItem(rec);
                    gitem = rec;
                }
            }
        }
        //pos and transform
        if (gitem) {
            QPointF p(node.namedItem("position").attributes().namedItem("x").nodeValue().toDouble(),
                      node.namedItem("position").attributes().namedItem("y").nodeValue().toDouble());
            gitem->setPos(p);
            gitem->setTransform(stringToTransform(
                node.namedItem("position").firstChild().firstChild().nodeValue()));
            int zValue = nodeAttributes.namedItem("z-index").nodeValue().toInt();
            gitem->setZValue(zValue);

            // effects
            QDomNode eff = items.item(i).namedItem("effect");
            if (!eff.isNull()) {
                QDomElement e = eff.toElement();
                if (e.attribute("type") == "blur") {
                    QGraphicsBlurEffect *blur = new QGraphicsBlurEffect();
                    blur->setBlurRadius(e.attribute("blurradius").toInt());
                    gitem->setGraphicsEffect(blur);
                } else if (e.attribute("type") == "shadow") {
                    QGraphicsDropShadowEffect *shadow = new QGraphicsDropShadowEffect();
                    shadow->setBlurRadius(e.attribute("blurradius").toInt());
                    shadow->setOffset(e.attribute("xoffset").toInt(),
                                      e.attribute("yoffset").toInt());
                    gitem->setGraphicsEffect(shadow);
                }
            }
        }
    }

    QDomNode n = title.firstChildElement("background");
    if (!n.isNull()) {
        QColor color = QColor(stringToColor(n.attributes().namedItem("color").nodeValue()));
        self->has_alpha = color.alpha() != 255;
        if (color.alpha() > 0) {
            QGraphicsRectItem *rec = scene->addRect(0,
                                                    0,
                                                    scene->width(),
                                                    scene->height(),
                                                    QPen(Qt::NoPen),
                                                    QBrush(color));
            rec->setZValue(-1100);
        }
    }

    QString startRect;
    n = title.firstChildElement("startviewport");
    // Check if node exists, if it has an x attribute, it is an old version title, don't use viewport
    if (!n.isNull() && !n.toElement().hasAttribute("x")) {
        startRect = n.attributes().namedItem("rect").nodeValue();
    }
    n = title.firstChildElement("endviewport");
    // Check if node exists, if it has an x attribute, it is an old version title, don't use viewport
    if (!n.isNull() && !n.toElement().hasAttribute("x")) {
        QString rect = n.attributes().namedItem("rect").nodeValue();
        if (startRect != rect) {
            mlt_properties_set(producer_props, "_endrect", rect.toUtf8().data());
        } else {
            mlt_properties_clear(producer_props, "_endrect");
        }
    }
    if (!startRect.isEmpty()) {
        mlt_properties_set(producer_props, "_startrect", startRect.toUtf8().data());
    }
    return;
}

int initTitleProducer(mlt_producer producer)
{
    if (!createQApplicationIfNeeded(MLT_PRODUCER_SERVICE(producer))) {
        return false;
    }
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    if (!QMetaType::type("QTextCursor")) {
        qRegisterMetaType<QTextCursor>("QTextCursor");
    }
#else
    if (!QMetaType::fromType<QTextCursor>().isRegistered()) {
        qRegisterMetaType<QTextCursor>();
    }
    if (!QMetaType::fromType<std::shared_ptr<TypeWriter>>().isRegistered()) {
        qRegisterMetaType<std::shared_ptr<TypeWriter>>();
    }
#endif
    return true;
}

/** The scene of the title at this position, loaded when it is missing or stale.
 * self->content changes whenever the scene shows something else than before.
 * The caller holds self->mutex.
*/
static QGraphicsScene *prepareScene(producer_ktitle self,
                                    mlt_frame frame,
                                    double position,
                                    int force_refresh)
{
    mlt_properties producer_props = MLT_PRODUCER_PROPERTIES(&self->parent);
    mlt_properties properties = MLT_FRAME_PROPERTIES(frame);

    // Rich text: an effect-stack typewriter supplies frame-local
    // XML. The cached scene must also be replaced when an effect is removed.
    const char *frameXml = mlt_properties_get(properties, "_kdenlivetitle_typewriter_xml");
    const char *cachedXml = mlt_properties_get(producer_props, "_typewriter_cached_xml");
    if ((frameXml && (!cachedXml || std::strcmp(frameXml, cachedXml) != 0))
        || (!frameXml && cachedXml)) {
        force_refresh = 1;
        if (frameXml)
            mlt_properties_set(producer_props, "_typewriter_cached_xml", frameXml);
        else
            mlt_properties_clear(producer_props, "_typewriter_cached_xml");
    }

    // restore QGraphicsScene
    QGraphicsScene *scene = static_cast<QGraphicsScene *>(
        mlt_properties_get_data(producer_props, "qscene", NULL));
    if (force_refresh == 1 && scene) {
        scene = NULL;
        mlt_properties_set_data(producer_props, "qscene", NULL, 0, NULL, NULL);
    }
    if (scene == NULL) {
        f_mutex.lock();
        scene = new QGraphicsScene();
        scene->setItemIndexMethod(QGraphicsScene::NoIndex);
        scene->setSceneRect(0,
                            0,
                            mlt_properties_get_int(properties, "width"),
                            mlt_properties_get_int(properties, "height"));
        if (frameXml) {
            loadFromXml(self, scene, frameXml, mlt_properties_get(producer_props, "templatetext"));
        } else if (mlt_properties_get(producer_props, "resource")
                   && mlt_properties_get(producer_props, "resource")[0] != '\0') {
            // The title has a resource property, so we read all properties from the resource.
            // Do not serialize the xmldata
            loadFromXml(self,
                        scene,
                        mlt_properties_get(producer_props, "_xmldata"),
                        mlt_properties_get(producer_props, "templatetext"));
        } else {
            // The title has no resource, all data should be serialized
            loadFromXml(self,
                        scene,
                        mlt_properties_get(producer_props, "xmldata"),
                        mlt_properties_get(producer_props, "templatetext"));
        }
        mlt_properties_set_data(producer_props,
                                "qscene",
                                scene,
                                0,
                                (mlt_destructor) qscene_delete,
                                NULL);
        f_mutex.unlock();
        self->content++;
    }

    // Effects
    bool changed = false;
    const QList<QGraphicsItem *> items = scene->items();
    for (QGraphicsItem *item : items) {
        if (auto *rich = dynamic_cast<RichTextReveal::Item *>(item)) {
            changed |= rich->setFrame(qint64(position));
        }
        auto *titem = dynamic_cast<PlainTextItem *>(item);
        if (titem && !titem->data(0).isNull()) {
            int itemId = titem->data(0).toInt();
            std::shared_ptr<TypeWriter> ptr = scene->property(QString::number(itemId).toLatin1())
                                                  .value<std::shared_ptr<TypeWriter>>();
            changed |= titem->typeText(ptr->render(position).c_str());
        }
    }
    if (changed) {
        self->content++;
    }
    return scene;
}

/** The part of the scene that the title shows, and where it moves to. end is
 * null when it stands still.
*/
static void titleRects(mlt_properties producer_props, QRectF *start, QRectF *end)
{
    *start = stringToRect(QString(mlt_properties_get(producer_props, "_startrect")));
    *end = stringToRect(QString(mlt_properties_get(producer_props, "_endrect")));
    if (start->isNull()) {
        *start = QRectF(0,
                        0,
                        mlt_properties_get_int(producer_props, "meta.media.width"),
                        mlt_properties_get_int(producer_props, "meta.media.height"));
    }
}

void drawKdenliveTitle(producer_ktitle self,
                       mlt_frame frame,
                       mlt_image_format format,
                       int width,
                       int height,
                       double position,
                       int force_refresh)
{
    // Obtain the producer
    mlt_producer producer = &self->parent;
    mlt_profile profile = mlt_service_profile(MLT_PRODUCER_SERVICE(producer));
    mlt_properties producer_props = MLT_PRODUCER_PROPERTIES(producer);

    // Obtain properties of frame
    mlt_properties properties = MLT_FRAME_PROPERTIES(frame);

    pthread_mutex_lock(&self->mutex);

    QGraphicsScene *scene = prepareScene(self, frame, position, force_refresh);

    // Check if we need to draw the image again
    bool animated = mlt_properties_get(producer_props, "_endrect") != NULL;

    if (self->drawn != self->content || width != self->current_width
        || height != self->current_height) {
        if (!animated) {
            // Cache image only if no animation
            self->current_image = NULL;
            mlt_properties_set_data(producer_props, "_cached_image", NULL, 0, NULL, NULL);
        }
        mlt_properties_set_int(producer_props, "force_reload", 0);
    }
    int image_size = width * height * 4;
    if (self->current_image == NULL || animated) {
        self->current_alpha = NULL;
        self->drawn = self->content;

        QRectF start, end;
        titleRects(producer_props, &start, &end);
        const QRectF source(0, 0, width, height);

        //must be extracted from kdenlive title
        self->rgba_image = (uint8_t *) mlt_pool_alloc(image_size);
        // Initialize the QImage with the MLT image because the data formats match.
        QImage img(self->rgba_image, width, height, QImage::Format_RGBA8888);
        img.fill(0);
        QPainter p1;
        p1.begin(&img);
        p1.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
                          | QPainter::HighQualityAntialiasing
#endif
        );
        //| QPainter::SmoothPixmapTransform );
        mlt_position anim_out = mlt_properties_get_position(producer_props, "_animation_out");

        if (end.isNull()) {
            scene->render(&p1, source, start, Qt::IgnoreAspectRatio);
        } else if (position > anim_out) {
            scene->render(&p1, source, end, Qt::IgnoreAspectRatio);
        } else {
            double percentage = 0;
            if (position && anim_out)
                percentage = position / anim_out;
            QPointF topleft = start.topLeft() + (end.topLeft() - start.topLeft()) * percentage;
            QPointF bottomRight = start.bottomRight()
                                  + (end.bottomRight() - start.bottomRight()) * percentage;
            const QRectF r1(topleft, bottomRight);
            scene->render(&p1, source, r1, Qt::IgnoreAspectRatio);
            if (profile && !profile->progressive) {
                int line = 0;
                double percentage_next_filed = (position + 0.5) / anim_out;
                QPointF topleft_next_field = start.topLeft()
                                             + (end.topLeft() - start.topLeft())
                                                   * percentage_next_filed;
                QPointF bottomRight_next_field = start.bottomRight()
                                                 + (end.bottomRight() - start.bottomRight())
                                                       * percentage_next_filed;
                const QRectF r2(topleft_next_field, bottomRight_next_field);
                QImage img1(width, height, QImage::Format_ARGB32);
                img1.fill(0);
                QPainter p2;
                p2.begin(&img1);
                p2.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
                                  | QPainter::HighQualityAntialiasing
#endif
                );
                scene->render(&p2, source, r2, Qt::IgnoreAspectRatio);
                p2.end();
                int next_field_line = (mlt_properties_get_int(producer_props, "top_field_first")
                                           ? 1
                                           : 0);
                for (line = next_field_line; line < height; line += 2) {
                    memcpy(img.scanLine(line), img1.scanLine(line), img.bytesPerLine());
                }
            }
        }
        p1.end();
        self->format = mlt_image_rgba;

        convert_qimage_to_mlt(&img, self->rgba_image, width, height);
        self->current_image = (uint8_t *) mlt_pool_alloc(image_size);
        memcpy(self->current_image, self->rgba_image, image_size);
        mlt_properties_set_data(producer_props,
                                "_cached_buffer",
                                self->rgba_image,
                                image_size,
                                mlt_pool_release,
                                NULL);
        mlt_properties_set_data(producer_props,
                                "_cached_image",
                                self->current_image,
                                image_size,
                                mlt_pool_release,
                                NULL);
        self->current_width = width;
        self->current_height = height;

        uint8_t *alpha = NULL;
        if ((alpha = mlt_frame_get_alpha(frame))) {
            self->current_alpha = (uint8_t *) mlt_pool_alloc(width * height);
            memcpy(self->current_alpha, alpha, width * height);
            mlt_properties_set_data(producer_props,
                                    "_cached_alpha",
                                    self->current_alpha,
                                    width * height,
                                    mlt_pool_release,
                                    NULL);
        }
    }

    // Convert image to requested format
    if (format != mlt_image_none && !mlt_image_format_is_gpu(format) && format != self->format) {
        uint8_t *buffer = NULL;
        if (self->format != mlt_image_rgba) {
            // Image buffer was previously converted, revert to original rgba buffer
            self->current_image = (uint8_t *) mlt_pool_alloc(image_size);
            memcpy(self->current_image, self->rgba_image, image_size);
            mlt_properties_set_data(producer_props,
                                    "_cached_image",
                                    self->current_image,
                                    image_size,
                                    mlt_pool_release,
                                    NULL);
            self->format = mlt_image_rgba;
        }

        // First, set the image so it can be converted when we get it
        mlt_frame_replace_image(frame, self->current_image, self->format, width, height);
        mlt_frame_set_image(frame, self->current_image, image_size, NULL);
        self->format = format;

        // get_image will do the format conversion
        mlt_frame_get_image(frame, &buffer, &format, &width, &height, 0);

        // cache copies of the image and alpha buffers
        if (buffer) {
            image_size = mlt_image_format_size(format, width, height, NULL);
            self->current_image = (uint8_t *) mlt_pool_alloc(image_size);
            memcpy(self->current_image, buffer, image_size);
            mlt_properties_set_data(producer_props,
                                    "_cached_image",
                                    self->current_image,
                                    image_size,
                                    mlt_pool_release,
                                    NULL);
        }
        if ((buffer = mlt_frame_get_alpha(frame))) {
            self->current_alpha = (uint8_t *) mlt_pool_alloc(width * height);
            memcpy(self->current_alpha, buffer, width * height);
            mlt_properties_set_data(producer_props,
                                    "_cached_alpha",
                                    self->current_alpha,
                                    width * height,
                                    mlt_pool_release,
                                    NULL);
        }
    }

    pthread_mutex_unlock(&self->mutex);
    mlt_properties_set_int(properties, "width", self->current_width);
    mlt_properties_set_int(properties, "height", self->current_height);
}

int publishKdenliveTitle(producer_ktitle self,
                         mlt_frame frame,
                         mlt_image_format requested,
                         int width,
                         int height,
                         double position,
                         int force_refresh,
                         uint8_t **image,
                         mlt_image_format *format)
{
    const placebo_compose *gpu = placebo_compose_wanted(frame, requested);
    mlt_properties producer_props = MLT_PRODUCER_PROPERTIES(&self->parent);
    mlt_profile profile = mlt_service_profile(MLT_PRODUCER_SERVICE(&self->parent));

    if (!gpu || width < 1 || height < 1) {
        return 1;
    }

    pthread_mutex_lock(&self->mutex);
    QGraphicsScene *scene = prepareScene(self, frame, position, force_refresh);
    QRectF start, end;
    titleRects(producer_props, &start, &end);
    const bool scroll = !end.isNull();
    const bool stale = !self->gpu_texture || self->gpu_drawn != self->content
                       || self->gpu_scroll != scroll || self->gpu_width != width
                       || self->gpu_height != height;
    double x = 0;
    double y = 0;

    if (scroll) {
        // A title that also zooms, or one shown in fields, is drawn for every frame.
        if (start.size() != end.size() || start.isEmpty() || (profile && !profile->progressive)) {
            pthread_mutex_unlock(&self->mutex);
            return 1;
        }
        const double scale_x = width / start.width();
        const double scale_y = height / start.height();
        const QRectF path = start.united(end);
        if (stale) {
            const double w = ceil(path.width() * scale_x);
            const double h = ceil(path.height() * scale_y);
            releaseKdenliveTitle(self);
            // The GPU refuses larger ones, so do not draw them for nothing.
            if (w <= 16384 && h <= 16384 && w * h <= 32 << 20) {
                QImage img(int(w), int(h), QImage::Format_RGBA8888);
                img.fill(0);
                QPainter painter(&img);
                painter.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing);
                scene->render(&painter,
                              QRectF(0, 0, w, h),
                              QRectF(path.x(), path.y(), w / scale_x, h / scale_y),
                              Qt::IgnoreAspectRatio);
                painter.end();
                self->gpu_texture = gpu->texture_new(img.constBits(), img.width(), img.height());
            }
        }
        const mlt_position anim_out = mlt_properties_get_position(producer_props, "_animation_out");
        double percentage = 0;
        if (position > anim_out)
            percentage = 1;
        else if (position && anim_out)
            percentage = position / anim_out;
        const QPointF moved = start.topLeft() + (end.topLeft() - start.topLeft()) * percentage
                              - path.topLeft();
        x = moved.x() * scale_x;
        y = moved.y() * scale_y;
    } else if (stale) {
        pthread_mutex_unlock(&self->mutex);
        drawKdenliveTitle(self, frame, requested, width, height, position, 0);
        pthread_mutex_lock(&self->mutex);
        releaseKdenliveTitle(self);
        if (self->current_image) {
            self->gpu_texture = gpu->texture_new(self->rgba_image, width, height);
        }
    }

    int error = 1;
    if (self->gpu_texture) {
        self->gpu_drawn = self->content;
        self->gpu_scroll = scroll;
        self->gpu_width = width;
        self->gpu_height = height;
        error = gpu->texture_publish(frame,
                                     self->gpu_texture,
                                     x,
                                     y,
                                     width,
                                     height,
                                     requested,
                                     image,
                                     format);
    }
    pthread_mutex_unlock(&self->mutex);
    return error;
}

void releaseKdenliveTitle(producer_ktitle self)
{
    if (self->gpu_texture) {
        const placebo_compose *gpu = static_cast<const placebo_compose *>(
            mlt_properties_get_data(mlt_global_properties(), PLACEBO_COMPOSE_PROPERTY, NULL));
        if (gpu)
            gpu->texture_free(self->gpu_texture);
        self->gpu_texture = NULL;
    }
}
