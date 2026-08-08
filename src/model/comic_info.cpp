#include "model/comic_info.h"

#include <QLatin1String>
#include <QXmlStreamReader>

namespace ur {

namespace {

// Nothing in the archive is trusted for length. A --probe of a hostile file
// prints <Title> straight to stdout, where a library reads it into its catalog
// and renders it in a shelf — a 500 MB title would cost memory in both
// processes and corrupt the display in one of them. Real titles are short.
constexpr int kMaxFieldChars = 512;

// Likewise for <Pages>: the map is keyed by an attacker-chosen page number, so
// millions of <Page Image="N"/> elements would otherwise become millions of
// QHash entries for a book with three pages.
constexpr int kMaxPageHints = 4096;

QString field(QXmlStreamReader& r)
{
    return r.readElementText().trimmed().left(kMaxFieldChars);
}

MangaHint parseMangaValue(const QString& v)
{
    if (v.compare(QLatin1String("YesAndRightToLeft"), Qt::CaseInsensitive) == 0)
        return MangaHint::YesAndRTL;
    if (v.compare(QLatin1String("Yes"), Qt::CaseInsensitive) == 0)
        return MangaHint::Yes;
    if (v.compare(QLatin1String("No"), Qt::CaseInsensitive) == 0)
        return MangaHint::No;
    return MangaHint::Unknown;
}

bool parseBoolAttr(QStringView v)
{
    return v.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0
        || v == QLatin1String("1");
}

// <Volume> / <Number> as an integer, when the text is one ("3", "03"). A
// non-integral issue number ("1.5") yields nullopt — best-effort, never wrong.
std::optional<int> parseIntElement(const QString& text)
{
    bool ok = false;
    const int v = text.trimmed().toInt(&ok);
    if (!ok)
        return std::nullopt;
    return v;
}

} // namespace

ComicInfoHints ComicInfoHints::parse(const QByteArray& xml)
{
    ComicInfoHints out;
    if (xml.isEmpty())
        return out;

    QXmlStreamReader r(xml);
    while (!r.atEnd() && !r.hasError()) {
        r.readNext();
        if (!r.isStartElement())
            continue;

        const QStringView name = r.name();
        if (name == QLatin1String("Manga")) {
            out.manga = parseMangaValue(field(r));
        } else if (name == QLatin1String("Title")) {
            out.title = field(r);
        } else if (name == QLatin1String("Series")) {
            out.series = field(r);
        } else if (name == QLatin1String("Volume")) {
            out.volume = parseIntElement(field(r));
        } else if (name == QLatin1String("Number")) {
            out.number = parseIntElement(field(r));
        } else if (name == QLatin1String("Page")) {
            if (out.pages.size() >= kMaxPageHints)
                continue;
            const QXmlStreamAttributes attrs = r.attributes();
            if (!attrs.hasAttribute(QLatin1String("Image")))
                continue;
            bool ok = false;
            const int idx = attrs.value(QLatin1String("Image")).toInt(&ok);
            if (!ok || idx < 0)
                continue;
            ComicInfoPage p;
            if (attrs.hasAttribute(QLatin1String("DoublePage")))
                p.doublePage = parseBoolAttr(attrs.value(QLatin1String("DoublePage")));
            if (attrs.hasAttribute(QLatin1String("Type")))
                p.type = attrs.value(QLatin1String("Type")).left(kMaxFieldChars).toString();
            out.pages.insert(idx, p);
        }
    }
    return out;
}

std::optional<ReadingDirection> ComicInfoHints::readingDirection() const
{
    switch (manga) {
    case MangaHint::YesAndRTL:
        return ReadingDirection::RightToLeft;
    case MangaHint::No:
        return ReadingDirection::LeftToRight;
    case MangaHint::Yes:
    case MangaHint::Unknown:
        return std::nullopt;          // ambiguous — let other layers decide
    }
    return std::nullopt;
}

} // namespace ur
