#include "Theme.hpp"

#include <QApplication>
#include <QDialog>
#include <QDir>
#include <QFileInfo>
#include <QLayout>
#include <QPolygonF>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QEvent>
#include <QFontDatabase>
#include <QRawFont>
#include <QSet>
#include <QHash>
#include <QtGlobal>
#include <QFontInfo>
#include <QFontMetrics>
#include <QHeaderView>
#include <QStyle>
#include <QListWidget>
#include <QPainter>
#include <QTableWidget>

namespace zledger {
namespace theme {
namespace {

const QColor kPaper("#f6efdc");
const QColor kPaperDark("#ece2c8");
const QColor kField("#fbf6e8");
const QColor kBlack("#2b2721");
const QColor kRed("#a62922");
const QColor kStrongInk("#14110d"); // Net worth line: darker than the body ink
const QColor kRule("#d5ccb4");
const QColor kMargin("#e0b4a6");
const QColor kSelected("#e6d9b8");


QString resolvedFamily();

FontSize g_size = FontSize::Medium;
bool g_loaded = false;

QString preferencesPath() {
  QString root;
  const QByteArray xdg = qgetenv("XDG_CONFIG_HOME");
  if (!xdg.isEmpty())
    root = QFile::decodeName(xdg);
  else
    root = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
  return root + QStringLiteral("/zledger/settings.ini");
}

double factor() {
  if (!g_loaded)
    loadFontSize();
  switch (g_size) {
  case FontSize::Small: return 9.0 / 11.0;
  case FontSize::Large: return 14.0 / 11.0;
  case FontSize::Medium: break;
  }
  return 1.0;
}

int px(int value) { return qRound(value * factor()); }


// Register headers use the same compact padding for every column.
class RegisterHeader : public QHeaderView {
public:
  explicit RegisterHeader(QWidget *parent) : QHeaderView(Qt::Horizontal, parent) {}

  QFont headerFont() const {
    QFont f = theme::font();
    f.setStyleHint(QFont::Serif);
    f.setBold(true);
    return f;
  }

protected:
  void paintSection(QPainter *painter, const QRect &rect, int logicalIndex) const override {
    if (!rect.isValid())
      return;
    painter->save();
    painter->setClipRect(rect, Qt::IntersectClip);
    painter->fillRect(rect, kPaperDark);
    painter->fillRect(QRect(rect.left(), rect.bottom() - 1, rect.width(), 2), QColor("#a39475"));
    painter->setPen(QColor("#d8ccb0"));
    painter->drawLine(rect.topRight(), rect.bottomRight());
    painter->setFont(headerFont());
    painter->setPen(kBlack);
    const QString text = model()->headerData(logicalIndex, Qt::Horizontal, Qt::DisplayRole).toString();
    painter->drawText(rect.adjusted(px(5), 0, -px(5), -2), static_cast<int>(defaultAlignment()), text);
    painter->restore();
  }
};

// Width of the drawn warning icon, the short marker, and its gap.
int markerIconSize() { return qMax(8, QFontMetrics(font()).ascent() - px(2)); }

int markerWidth(const QFont &f) {
  const QFontMetrics metrics(f);
  return markerIconSize() + px(5) + metrics.horizontalAdvance(preOpeningMarker());
}

// QTableWidget that continues the ruled lines below its last row.
class LedgerTable : public QTableWidget {
public:
  LedgerTable(int rows, int columns, QWidget *parent) : QTableWidget(rows, columns, parent) {}

  void setMinimums(const QList<int> &minimums, const QList<int> &compact, int description) {
    m_minimums = minimums;
    m_compact = compact;
    m_description = description;
    distribute();
  }

protected:
  bool viewportEvent(QEvent *event) override {
    const bool result = QTableWidget::viewportEvent(event);
    if (event->type() == QEvent::Resize)
      distribute();
    return result;
  }

private:
  QList<int> m_minimums;
  QList<int> m_compact;
  int m_description = -1;
  bool m_distributing = false;

  void distribute() {
    if (m_minimums.isEmpty() || m_distributing)
      return;
    m_distributing = true;
    int total = 0;
    for (int w : m_minimums)
      total += w;
    if (total > viewport()->width() && m_compact.size() == m_minimums.size()) {
      // Only free-text columns shrink. Numeric columns keep their full content.
      int reducible = 0;
      for (int c = 0; c < m_minimums.size(); ++c)
        reducible += m_minimums.at(c) - m_compact.at(c);
      const int deficit = qMin(total - viewport()->width(), reducible);
      QList<int> widths = m_minimums;
      int removed = 0;
      for (int c = 0; c < widths.size(); ++c) {
        const int room = m_minimums.at(c) - m_compact.at(c);
        if (room <= 0 || reducible <= 0)
          continue;
        const int take = qMin(room, static_cast<int>(static_cast<qint64>(deficit) * room / reducible));
        widths[c] -= take;
        removed += take;
      }
      for (int c = 0; c < widths.size() && removed < deficit; ++c) {
        const int take = qMin(widths.at(c) - m_compact.at(c), deficit - removed);
        widths[c] -= take;
        removed += take;
      }
      for (int c = 0; c < widths.size() && c < columnCount(); ++c)
        setColumnWidth(c, widths.at(c));
      m_distributing = false;
      return;
    }
    const int available = qMax(0, viewport()->width() - total);
    // First separate the columns a little, then give spare room to Description and Notes.
    const int columns = static_cast<int>(m_minimums.size());
    const int perColumn = qMin(px(6), available / (2 * columns));
    const int extra = available - perColumn * columns;
    // Give most spare room to Description and the rest to Notes.
    int notes = -1;
    for (int c = 0; c < m_minimums.size(); ++c) {
      if (horizontalHeaderItem(c) && horizontalHeaderItem(c)->text() == QLatin1String("Notes"))
        notes = c;
    }
    const int notesExtra = notes >= 0 ? extra / 4 : 0;
    for (int c = 0; c < m_minimums.size() && c < columnCount(); ++c) {
      int w = m_minimums.at(c) + perColumn;
      if (c == m_description)
        w += extra - notesExtra;
      if (c == notes)
        w += notesExtra;
      setColumnWidth(c, w);
    }
    m_distributing = false;
  }

protected:
  void paintEvent(QPaintEvent *event) override {
    QTableWidget::paintEvent(event);
    QPainter p(viewport());
    const QRect area = viewport()->rect();
    const int height = theme::rowHeight();
    setProperty("ruledLineSpacing", height);
    int y = 0;
    if (rowCount() > 0)
      y = rowViewportPosition(rowCount() - 1) + rowHeight(rowCount() - 1);
    if (y < 0 || y >= area.height())
      return;
    p.setPen(kRule);
    for (int line = y + height - 1; line < area.height(); line += height)
      p.drawLine(0, line, area.right(), line);
    if (columnCount() > 0) {
      const int x = columnViewportPosition(0) + columnWidth(0) - 1;
      p.setPen(kMargin);
      p.drawLine(x, y, x, area.bottom());
    }
  }
};

QString resolvedFamily() {
  const QStringList chain = {QStringLiteral("Libre Baskerville"), QStringLiteral("EB Garamond"),
                             QStringLiteral("Georgia"), QStringLiteral("Times New Roman"),
                             QStringLiteral("Liberation Serif"), QStringLiteral("Noto Serif"),
                             QStringLiteral("DejaVu Serif"), QStringLiteral("Times")};
  const QStringList installed = QFontDatabase::families();
  for (const QString &family : chain) {
    if (installed.contains(family, Qt::CaseInsensitive))
      return family;
  }
  QFont generic;
  generic.setStyleHint(QFont::Serif);
  return QFontInfo(generic).family();
}

void scaleLayout(QLayout *layout) {
  if (!layout)
    return;
  const double current = factor();
  if (!layout->property("zledgerBaseMargins").isValid()) {
    layout->setProperty("zledgerBaseMargins", QVariant::fromValue(layout->contentsMargins()));
    layout->setProperty("zledgerBaseSpacing", layout->spacing());
  }
  const QMargins m = layout->property("zledgerBaseMargins").value<QMargins>();
  const int spacing = layout->property("zledgerBaseSpacing").toInt();

  // Negative values mean Qt defaults derived from the style. Resolve those only
  // when scaling away from the default size.
  auto scaleMargin = [current](int value, int fallback) {
    if (value >= 0)
      return qRound(value * current);
    return current == 1.0 ? value : qRound(fallback * current);
  };
  int fallback = 11;
  if (qobject_cast<QLayout *>(layout->parent()))
    fallback = 0;
  else if (QWidget *owner = layout->parentWidget())
    fallback = owner->isWindow() ? 11 : 9;
  if (m.left() >= 0 || m.top() >= 0 || m.right() >= 0 || m.bottom() >= 0 || current != 1.0) {
    layout->setContentsMargins(scaleMargin(m.left(), fallback), scaleMargin(m.top(), fallback),
                               scaleMargin(m.right(), fallback), scaleMargin(m.bottom(), fallback));
  }
  if (spacing >= 0)
    layout->setSpacing(qRound(spacing * current));
  else
    layout->setSpacing(current == 1.0 ? -1 : qRound(6 * current));

  for (int i = 0; i < layout->count(); ++i) {
    if (QLayout *child = layout->itemAt(i)->layout())
      scaleLayout(child);
  }
  layout->invalidate();
}

void scaleWidgetLayouts(QWidget *widget) {
  if (widget->layout())
    scaleLayout(widget->layout());
  if (qobject_cast<QDialog *>(widget)) {
    if (!widget->property("zledgerBaseMinimum").isValid())
      widget->setProperty("zledgerBaseMinimum", QVariant::fromValue(widget->minimumSize()));
    const QSize base = widget->property("zledgerBaseMinimum").toSize();
    const QSize wanted(px(base.width()), px(base.height()));
    if (widget->minimumWidth() != wanted.width() && base.width() > 0)
      widget->setMinimumWidth(wanted.width());
    if (widget->minimumHeight() != wanted.height() && base.height() > 0)
      widget->setMinimumHeight(wanted.height());
  }
}

class ScaleFilter : public QObject {
public:
  explicit ScaleFilter(QObject *parent) : QObject(parent) {}

protected:
  bool eventFilter(QObject *object, QEvent *event) override {
    if ((event->type() == QEvent::Polish || event->type() == QEvent::Show) && object->isWidgetType())
      scaleWidgetLayouts(static_cast<QWidget *>(object));
    return QObject::eventFilter(object, event);
  }
};

void installScaleFilter() {
  if (!qApp || qApp->property("zledgerScaleFilter").toBool())
    return;
  qApp->setProperty("zledgerScaleFilter", true);
  qApp->installEventFilter(new ScaleFilter(qApp));
}

void resetStyle(QWidget *w) {
  w->style()->unpolish(w);
  w->style()->polish(w);
  w->update();
}

} // namespace

void loadFontSize() {
  QSettings settings(preferencesPath(), QSettings::IniFormat);
  const QString value = settings.value(QStringLiteral("view/fontSize"), QStringLiteral("medium")).toString();
  g_size = FontSize::Medium;
  if (value == QLatin1String("small"))
    g_size = FontSize::Small;
  else if (value == QLatin1String("large"))
    g_size = FontSize::Large;
  g_loaded = true;
}

FontSize fontSize() {
  if (!g_loaded)
    loadFontSize();
  return g_size;
}

double scaleFactor() { return factor(); }
int scaled(int pixels) { return px(pixels); }

int rowHeight() {
  // 32 pixels at Medium; always enough room for the current font.
  return qMax(px(32), QFontMetrics(font()).height() + px(8));
}

void setFontSize(FontSize size) {
  const int clamped = qBound(0, static_cast<int>(size), 2);
  g_size = static_cast<FontSize>(clamped);
  g_loaded = true;
  const QString path = preferencesPath();
  QDir().mkpath(QFileInfo(path).absolutePath());
  {
    QSettings settings(path, QSettings::IniFormat);
    const QString value = g_size == FontSize::Small ? QStringLiteral("small")
                          : g_size == FontSize::Large ? QStringLiteral("large")
                                                      : QStringLiteral("medium");
    settings.setValue(QStringLiteral("view/fontSize"), value);
    settings.sync();
  }
  if (auto *app = qobject_cast<QApplication *>(QCoreApplication::instance())) {
    app->setPalette(palette());
    app->setFont(font());
    // The main window rebuilds its pages. Restyle every themed top-level window,
    // including open dialogs; dialogs opened later call apply() themselves.
    const auto windows = app->topLevelWidgets();
    for (QWidget *w : windows) {
      if (w->property("zledgerThemed").toBool() || qobject_cast<QDialog *>(w)) {
        apply(w);
        scaleWidgetLayouts(w);
        const auto children = w->findChildren<QWidget *>();
        for (QWidget *child : children)
          scaleWidgetLayouts(child);
      }
    }
    if (!app->styleSheet().isEmpty())
      app->setStyleSheet(styleSheet());
  }
}

void stepFontSize(int steps) {
  setFontSize(static_cast<FontSize>(qBound(0, static_cast<int>(fontSize()) + steps, 2)));
}

QColor ink(Cents amount) { return amount < 0 ? kRed : kBlack; }

QColor accountAccent(bool bank) { return accountAccent(bank ? AccountType::Bank : AccountType::Brokerage); }

QColor accountAccent(AccountType type) {
  if (type == AccountType::CreditCard)
    return QColor(QStringLiteral("#9a6a3a"));
  return QColor(type == AccountType::Bank ? QStringLiteral("#52748c") : QStringLiteral("#5d7d50"));
}


// ---------------------------------------------------------------------------
// Money figures.
//
// The ledger typeface is whichever serif the system offers first (EB Garamond
// on a typical Linux desktop, Georgia on macOS). Some of these faces default to
// old-style figures, where 3, 4, 5, 7 and 9 drop below the baseline, so a 4 can
// look like a 1. Money is drawn with lining, tabular figures instead.

enum class FigureStyle { Lining, Oldstyle, Unknown };

struct FaceFigures {
  bool lnum = false; // the face has an 'lnum' feature that changes its digits
  bool tnum = false; // the face has a 'tnum' feature
  FigureStyle style = FigureStyle::Unknown;
};

quint16 be16(const QByteArray &d, qsizetype at) {
  if (at < 0 || at + 2 > d.size())
    return 0;
  return static_cast<quint16>((static_cast<quint8>(d.at(at)) << 8) | static_cast<quint8>(d.at(at + 1)));
}

quint32 be32(const QByteArray &d, qsizetype at) {
  return (static_cast<quint32>(be16(d, at)) << 16) | be16(d, at + 2);
}

// Feature tags in an OpenType GSUB table.
QSet<QByteArray> gsubFeatures(const QByteArray &gsub) {
  QSet<QByteArray> tags;
  if (gsub.size() < 10)
    return tags;
  const qsizetype list = be16(gsub, 6);
  const quint16 count = be16(gsub, list);
  for (quint16 i = 0; i < count; ++i) {
    const qsizetype rec = list + 2 + 6 * i;
    if (rec + 6 > gsub.size())
      break;
    tags.insert(gsub.mid(rec, 4));
  }
  return tags;
}

// Glyphs that the 'lnum' feature substitutes, from its single-substitution lookups.
QHash<quint16, quint16> lnumSubstitutions(const QByteArray &gsub) {
  QHash<quint16, quint16> map;
  if (gsub.size() < 10)
    return map;
  const qsizetype features = be16(gsub, 6);
  const qsizetype lookups = be16(gsub, 8);
  const quint16 featureCount = be16(gsub, features);
  QList<quint16> lookupIds;
  for (quint16 i = 0; i < featureCount; ++i) {
    const qsizetype rec = features + 2 + 6 * i;
    if (rec + 6 > gsub.size())
      break;
    if (gsub.mid(rec, 4) != "lnum")
      continue;
    const qsizetype feature = features + be16(gsub, rec + 4);
    const quint16 n = be16(gsub, feature + 2);
    for (quint16 k = 0; k < n; ++k)
      lookupIds.append(be16(gsub, feature + 4 + 2 * k));
  }
  const quint16 lookupCount = be16(gsub, lookups);
  for (quint16 id : lookupIds) {
    if (id >= lookupCount)
      continue;
    const qsizetype lookup = lookups + be16(gsub, lookups + 2 + 2 * id);
    if (be16(gsub, lookup) != 1) // single substitution only
      continue;
    const quint16 subtables = be16(gsub, lookup + 4);
    for (quint16 s = 0; s < subtables; ++s) {
      const qsizetype sub = lookup + be16(gsub, lookup + 6 + 2 * s);
      const quint16 format = be16(gsub, sub);
      const qsizetype coverage = sub + be16(gsub, sub + 2);
      QList<quint16> glyphs;
      if (be16(gsub, coverage) == 1) {
        const quint16 n = be16(gsub, coverage + 2);
        for (quint16 k = 0; k < n; ++k)
          glyphs.append(be16(gsub, coverage + 4 + 2 * k));
      } else if (be16(gsub, coverage) == 2) {
        const quint16 n = be16(gsub, coverage + 2);
        for (quint16 k = 0; k < n; ++k) {
          const qsizetype range = coverage + 4 + 6 * k;
          const quint16 first = be16(gsub, range);
          const quint16 last = be16(gsub, range + 2);
          for (quint32 g = first; g <= last && g - first < 64; ++g)
            glyphs.append(static_cast<quint16>(g));
        }
      }
      if (format == 1) {
        const qint16 delta = static_cast<qint16>(be16(gsub, sub + 4));
        for (quint16 g : glyphs)
          map.insert(g, static_cast<quint16>(g + delta));
      } else if (format == 2) {
        const quint16 n = be16(gsub, sub + 4);
        for (qsizetype k = 0; k < glyphs.size() && k < n; ++k)
          map.insert(glyphs.at(k), be16(gsub, sub + 6 + 2 * k));
      }
    }
  }
  return map;
}

// Glyphs for the digits 0-9 from the cmap table (formats 4 and 12).
QHash<char32_t, quint16> cmapDigits(const QByteArray &cmap) {
  QHash<char32_t, quint16> map;
  if (cmap.size() < 4)
    return map;
  const quint16 n = be16(cmap, 2);
  qsizetype chosen = -1;
  int chosenScore = -1;
  for (quint16 i = 0; i < n; ++i) {
    const qsizetype rec = 4 + 8 * i;
    const quint16 platform = be16(cmap, rec);
    const quint16 encoding = be16(cmap, rec + 2);
    int score = -1;
    if (platform == 3 && encoding == 10)
      score = 4;
    else if (platform == 0 && encoding >= 4)
      score = 3;
    else if (platform == 3 && encoding == 1)
      score = 2;
    else if (platform == 0)
      score = 1;
    if (score > chosenScore) {
      chosenScore = score;
      chosen = be32(cmap, rec + 4);
    }
  }
  if (chosen < 0 || chosenScore < 0)
    return map;
  const quint16 format = be16(cmap, chosen);
  if (format == 4) {
    const quint16 segs = be16(cmap, chosen + 6) / 2;
    const qsizetype ends = chosen + 14;
    const qsizetype starts = ends + 2 * segs + 2;
    const qsizetype deltas = starts + 2 * segs;
    const qsizetype ranges = deltas + 2 * segs;
    for (quint16 s = 0; s < segs; ++s) {
      const quint16 end = be16(cmap, ends + 2 * s);
      const quint16 start = be16(cmap, starts + 2 * s);
      const qint16 delta = static_cast<qint16>(be16(cmap, deltas + 2 * s));
      const quint16 range = be16(cmap, ranges + 2 * s);
      if (start > 0x39 || end < 0x30)
        continue;
      for (quint32 c = qMax<quint32>(start, 0x30); c <= qMin<quint32>(end, 0x39); ++c) {
        quint16 g = 0;
        if (range == 0) {
          g = static_cast<quint16>(c + delta);
        } else {
          g = be16(cmap, ranges + 2 * s + range + 2 * (c - start));
          if (g)
            g = static_cast<quint16>(g + delta);
        }
        if (g)
          map.insert(c, g);
      }
    }
  } else if (format == 12) {
    const quint32 groups = be32(cmap, chosen + 12);
    for (quint32 k = 0; k < groups; ++k) {
      const qsizetype at = chosen + 16 + 12 * k;
      const quint32 start = be32(cmap, at);
      const quint32 end = be32(cmap, at + 4);
      if (start > 0x39 || end < 0x30)
        continue;
      for (quint32 c = qMax<quint32>(start, 0x30); c <= qMin<quint32>(end, 0x39); ++c)
        map.insert(c, static_cast<quint16>(be32(cmap, at + 8) + (c - start)));
    }
  }
  return map;
}

// Classifies the default digits of a face as lining or old-style by comparing
// their outlines with the face's own lining forms (the 'lnum' substitutes).
FigureStyle classifyDigits(const QRawFont &raw, const QHash<quint16, quint16> &lnum) {
  const QHash<char32_t, quint16> cmap = cmapDigits(raw.fontTable("cmap"));
  const qreal em = raw.unitsPerEm();
  if (cmap.isEmpty() || em <= 0)
    return FigureStyle::Unknown;
  if (!lnum.isEmpty()) {
    int compared = 0;
    int changed = 0;
    for (char32_t c = U'0'; c <= U'9'; ++c) {
      if (!cmap.contains(c) || !lnum.contains(cmap.value(c)))
        continue;
      ++compared;
      if (lnum.value(cmap.value(c)) != cmap.value(c))
        ++changed;
    }
    if (compared == 0)
      return FigureStyle::Lining; // 'lnum' does not touch the digits
    return changed * 2 >= compared ? FigureStyle::Oldstyle : FigureStyle::Lining;
  }
  // No 'lnum': old-style figures drop below the baseline (3, 4, 5, 7, 9),
  // lining figures sit on it. QRawFont coordinates point downward in pixels.
  int descenders = 0;
  for (char32_t c : {U'3', U'4', U'5', U'7', U'9'}) {
    if (!cmap.contains(c))
      continue;
    const QRectF box = raw.boundingRect(cmap.value(c));
    if (box.y() + box.height() > 0.04 * raw.pixelSize())
      ++descenders;
  }
  return descenders >= 2 ? FigureStyle::Oldstyle : FigureStyle::Lining;
}

FaceFigures faceFigures(const QFont &font) {
  static QHash<QString, FaceFigures> cache;
  const QRawFont raw = QRawFont::fromFont(font);
  const QString key = raw.familyName() + QLatin1Char('|') + raw.styleName() + QLatin1Char('|') +
                      QString::number(raw.weight());
  if (cache.contains(key))
    return cache.value(key);
  FaceFigures info;
  if (raw.isValid()) {
    const QByteArray gsub = raw.fontTable("GSUB");
    const QSet<QByteArray> features = gsubFeatures(gsub);
    info.tnum = features.contains("tnum");
    const QHash<quint16, quint16> lnum =
        features.contains("lnum") ? lnumSubstitutions(gsub) : QHash<quint16, quint16>{};
    info.style = classifyDigits(raw, lnum);
    info.lnum = features.contains("lnum") && info.style == FigureStyle::Oldstyle;
  }
  cache.insert(key, info);
  return info;
}

QString bundledFiguresFamily() {
  static QString family;
  static bool loaded = false;
  if (!loaded) {
    loaded = true;
    for (const char *file : {":/zledger/fonts/zledgerFigures-Regular.ttf", ":/zledger/fonts/zledgerFigures-Italic.ttf"}) {
      const int id = QFontDatabase::addApplicationFont(QLatin1String(file));
      if (id >= 0 && family.isEmpty()) {
        const QStringList families = QFontDatabase::applicationFontFamilies(id);
        if (!families.isEmpty())
          family = families.first();
      }
    }
  }
  return family;
}

// A serif with lining figures that is installed on this system.
QString liningSerifFamily() {
  const QStringList chain = {
#ifdef Q_OS_MACOS
      QStringLiteral("Times New Roman"), QStringLiteral("Times"),
#endif
      QStringLiteral("Liberation Serif"), QStringLiteral("Nimbus Roman"), QStringLiteral("DejaVu Serif"),
      QStringLiteral("Times New Roman"), QStringLiteral("Times")};
  const QStringList installed = QFontDatabase::families();
  for (const QString &candidate : chain) {
    if (!installed.contains(candidate, Qt::CaseInsensitive))
      continue;
    QFont probe(candidate);
    probe.setPointSizeF(12);
    if (faceFigures(probe).style != FigureStyle::Oldstyle)
      return candidate;
  }
  return QString();
}

bool forceFallback() {
  static const bool forced = qEnvironmentVariableIntValue("ZLEDGER_FORCE_MONEY_FONT_FALLBACK") == 1;
  return forced;
}

constexpr bool kHasFontFeatures =
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
    true;
#else
    false;
#endif


QFont moneyFont(const QFont &base) {
  QFont f = base;
  const QRawFont raw = QRawFont::fromFont(base);
  const FaceFigures figures = faceFigures(base);
  bool fallback = figures.style == FigureStyle::Oldstyle;
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
  if (!forceFallback() && figures.lnum)
    fallback = false;
#endif
  if (fallback) {
    // Qt cannot switch figures, or this face (such as EB Garamond Bold) has no
    // lining figures. The bundled family has no bold face, so Qt synthesizes
    // bold from its Regular lining outlines.
    const QString family = raw.familyName();
    const QString bundled = bundledFiguresFamily();
    if (!bundled.isEmpty() && family.startsWith(QLatin1String("EB Garamond"), Qt::CaseInsensitive)) {
      f.setStyleName(QString());
      f.setFamily(bundled);
    } else {
      const QString lining = liningSerifFamily();
      if (!lining.isEmpty()) {
        f.setStyleName(QString());
        f.setFamily(lining);
      }
    }
  }
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
  if (!forceFallback()) {
    f.setFeature(QFont::Tag("lnum"), 1);
    f.setFeature(QFont::Tag("tnum"), 1);
  }
#endif
  return f;
}

QFont moneyFont() { return moneyFont(font()); }

bool moneyFontUsesFallback() { return !kHasFontFeatures || forceFallback(); }

// Keeps a money widget's font in step with font size changes and restyles.
class MoneyFontFilter : public QObject {
public:
  using QObject::QObject;

protected:
  bool eventFilter(QObject *object, QEvent *event) override {
    if (object->isWidgetType() &&
        (event->type() == QEvent::FontChange || event->type() == QEvent::Polish ||
         event->type() == QEvent::StyleChange)) {
      auto *widget = static_cast<QWidget *>(object);
      if (!widget->property("zledgerMoneyFontBusy").toBool()) {
        const QFont want = moneyFont(widget->font());
        if (want != widget->font()) {
          widget->setProperty("zledgerMoneyFontBusy", true);
          widget->setFont(want);
          widget->setProperty("zledgerMoneyFontBusy", false);
        }
      }
    }
    return QObject::eventFilter(object, event);
  }
};

void applyMoneyFont(QWidget *widget) {
  if (!widget)
    return;
  if (!widget->property("zledgerMoneyFont").toBool()) {
    widget->setProperty("zledgerMoneyFont", true);
    static MoneyFontFilter *filter = new MoneyFontFilter(qApp);
    widget->installEventFilter(filter);
  }
  widget->setFont(moneyFont(widget->font()));
}

QFont font() {
  QFont f(resolvedFamily());
  f.setPointSizeF(11.0 * factor());
  f.setStyleHint(QFont::Serif);
  return f;
}

QPalette palette() {
  QPalette p;
  p.setColor(QPalette::Window, kPaper);
  p.setColor(QPalette::WindowText, kBlack);
  p.setColor(QPalette::Base, kPaper);
  p.setColor(QPalette::AlternateBase, kPaperDark);
  p.setColor(QPalette::Text, kBlack);
  p.setColor(QPalette::Button, kPaperDark);
  p.setColor(QPalette::ButtonText, kBlack);
  p.setColor(QPalette::BrightText, kRed);
  p.setColor(QPalette::Highlight, kSelected);
  p.setColor(QPalette::HighlightedText, kBlack);
  p.setColor(QPalette::ToolTipBase, kField);
  p.setColor(QPalette::ToolTipText, kBlack);
  p.setColor(QPalette::PlaceholderText, QColor("#756b59"));
  p.setColor(QPalette::Link, QColor("#3f6078"));
  for (const auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
    p.setColor(QPalette::Disabled, role, QColor("#857b68"));
  return p;
}

QString styleSheet() {
  QString css = QStringLiteral(R"(
QMainWindow, QDialog, QStackedWidget, QSplitter,
QWidget#summaryPage, QWidget#bankPage, QWidget#brokeragePage, QWidget#creditCardPage {
  background-color: @paper;
}
QWidget { color: @ink; font-family: "@font"; font-size: @basefont@; }
QToolBar {
  background-color: @dark;
  border: none;
  border-bottom: 2px solid #a39475;
  spacing: @4px@;
  padding: @4px@ @8px@;
}
QToolButton { background: transparent; border: 1px solid transparent; padding: @3px@ @9px@; }
QToolButton:hover { background: @paper; border-color: #c4b695; }
QToolButton:pressed { background: #e6d9b8; }
QSplitter::handle { background: #cfc2a4; width: 1px; }

QListWidget#sidebar {
  background-color: #f0e7d0;
  border: none;
  border-right: 1px solid #cfc2a4;
  padding-top: @8px@;
  outline: none;
}
QListWidget#sidebar::item { padding: @9px@ @12px@; border-bottom: 1px solid @rule; }

QTableWidget {
  background-color: @paper;
  alternate-background-color: @paper;
  border: 1px solid #cbbd9e;
  gridline-color: @rule;
  outline: none;
  selection-background-color: #e6d9b8;
  selection-color: @ink;
}
QHeaderView::section {
  background-color: @dark;
  color: @ink;
  font-weight: bold;
  border: none;
  border-bottom: 2px solid #a39475;
  border-right: 1px solid #d8ccb0;
  padding: @6px@ @4px@;
}
QTableCornerButton::section { background-color: @dark; border: none; }

QLabel#accountHeader {
  background: transparent;
  padding: @8px@ @12px@;
}
QWidget#accountHeaderBar {
  border-bottom: 1px solid #c4b695;
}
QWidget#accountHeaderBar[accountType="bank"] {
  background-color: @bank;
  border-left: 6px solid #52748c;
}
QWidget#accountHeaderBar[accountType="brokerage"] {
  background-color: @brokerage;
  border-left: 6px solid #5d7d50;
}
QWidget#accountHeaderBar[accountType="credit_card"] {
  background-color: @creditcard;
  border-left: 6px solid #9a6a3a;
}
QGroupBox#securitySettings {
  border: 1px solid @rule;
  margin-top: @12px@;
  padding: @12px@ @8px@ @8px@ @8px@;
  font-weight: bold;
}
QGroupBox#securitySettings::title {
  subcontrol-origin: margin;
  left: @10px@;
  padding: 0 @4px@;
}
QGroupBox#securitySettings QLabel, QGroupBox#securitySettings QComboBox { font-weight: normal; }
QLabel#settingsError { color: @red; }
QLabel#openingDateWarning { color: @red; }
QFrame#idleLockNotice {
  background-color: @dark;
  border-bottom: 2px solid @margin;
}
QLabel#idleLockNoticeLabel { background: transparent; color: @red; font-weight: bold; }
QLabel#idleLockCountdown { color: @ink; }
QLabel#summaryHint, QLabel#quoteStatus, QLabel#accountNote { color: #665b48; font-style: italic; }
QLabel#quoteStatus[stale="true"] { color: @red; font-weight: bold; }
QLabel[zledgerMoneyFont="true"], QLineEdit[zledgerMoneyFont="true"] {
  font-family: "@moneyfont";
}
QLabel#summaryTotal {
  font-family: "@boldmoneyfont";
  font-weight: bold;
  font-size: @totalfont@;
  color: @strongink;
  border-top: 1px solid #8f8064;
  border-bottom: 3px double #8f8064;
  padding: @8px@ @6px@;
}
QLabel#summaryTotal[negative="true"] { color: @red; }

QLineEdit {
  background-color: #fbf6e8;
  color: @ink;
  border: 1px solid #b9aa89;
  border-bottom: 2px solid #9e8e6d;
  padding: @5px@ @7px@;
  selection-background-color: #e6d9b8;
  selection-color: @ink;
}
QLineEdit:focus { border-bottom: 2px solid #52748c; }
QPushButton {
  background-color: @dark;
  color: @ink;
  border: 1px solid #a89570;
  padding: @5px@ @14px@;
  min-width: @60px@;
}
QPushButton:hover { background-color: #e3d6b6; }
QPushButton:pressed { background-color: #d8c9a5; }
QPushButton:default { border-color: #6f6048; }
QComboBox:disabled { color: #857b68; background-color: #ece2c8; }
QPushButton:disabled { color: #857b68; background-color: @paper; border-color: #cfc2a4; }

QScrollBar:vertical { background: @paper; width: @12px@; margin: 0; }
QScrollBar::handle:vertical { background: #c8b995; min-height: @24px@; }
QScrollBar:horizontal { background: @paper; height: @12px@; margin: 0; }
QScrollBar::handle:horizontal { background: #c8b995; min-width: @24px@; }
QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; }
QToolTip { background-color: #fbf6e8; color: @ink; border: 1px solid #a89570; }
)");
  static const QRegularExpression metric(QStringLiteral("@([0-9]+)px@"));
  QString scaledCss;
  qsizetype last = 0;
  auto it = metric.globalMatch(css);
  while (it.hasNext()) {
    const auto match = it.next();
    scaledCss += css.mid(last, match.capturedStart() - last);
    scaledCss += QString::number(px(match.captured(1).toInt())) + QStringLiteral("px");
    last = match.capturedEnd();
  }
  scaledCss += css.mid(last);
  css = scaledCss;
  css.replace(QStringLiteral("@basefont@"), QStringLiteral("%1pt").arg(11.0 * factor()));
  css.replace(QStringLiteral("@totalfont@"), QStringLiteral("%1pt").arg(17.0 * factor()));
  css.replace(QStringLiteral("@paper"), kPaper.name());
  css.replace(QStringLiteral("@dark"), kPaperDark.name());
  css.replace(QStringLiteral("@ink"), kBlack.name());
  css.replace(QStringLiteral("@strongink"), kStrongInk.name());
  css.replace(QStringLiteral("@red"), kRed.name());
  css.replace(QStringLiteral("@rule"), kRule.name());
  css.replace(QStringLiteral("@margin"), kMargin.name());
  css.replace(QStringLiteral("@bank"), QLatin1String(kBankColor));
  css.replace(QStringLiteral("@brokerage"), QLatin1String(kBrokerageColor));
  css.replace(QStringLiteral("@creditcard"), QLatin1String(kCreditCardColor));
  QFont boldBase = font();
  boldBase.setBold(true);
  css.replace(QStringLiteral("@boldmoneyfont"), moneyFont(boldBase).family());
  css.replace(QStringLiteral("@moneyfont"), moneyFont().family());
  css.replace(QStringLiteral("@font"), resolvedFamily());
  return css;
}

void apply(QApplication &app) {
  installScaleFilter();
  app.setPalette(palette());
  app.setFont(font());
  app.setStyleSheet(styleSheet());
}

void apply(QWidget *widget) {
  installScaleFilter();
  widget->setProperty("zledgerThemed", true);
  widget->setPalette(palette());
  widget->setFont(font());
  widget->setStyleSheet(styleSheet());
}

QString amountHtml(Cents amount) {
  return QStringLiteral("<span style='color:%1; font-family:&quot;%2&quot;;'>%3</span>")
      .arg(ink(amount).name(), moneyFont().family().toHtmlEscaped(), formatCents(amount).toHtmlEscaped());
}

QTableWidget *createTable(const QStringList &headers, QWidget *parent) {
  auto *t = new LedgerTable(0, static_cast<int>(headers.size()), parent);
  t->setHorizontalHeaderLabels(headers);
  t->setShowGrid(false);
  t->setAlternatingRowColors(false);
  t->setFrameShape(QFrame::NoFrame);
  t->verticalHeader()->setDefaultSectionSize(rowHeight());
  t->verticalHeader()->setVisible(false);
  t->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
  t->horizontalHeader()->setHighlightSections(false);
  t->setItemDelegate(new LedgerDelegate(t));
  t->viewport()->setPalette(palette());
  return t;
}

void styleSidebar(QListWidget *sidebar) { sidebar->setItemDelegate(new SidebarDelegate(sidebar)); }

bool isMoneyCell(const QTableWidgetItem *item) {
  if (!item)
    return false;
  if (item->data(kAmountRole).isValid() || item->data(kMoneyTextRole).isValid())
    return true;
  if (item->data(kPreOpeningMarkerRole).toBool())
    return false;
  static const QRegularExpression currency(QStringLiteral("-?[$][0-9]"));
  return item->text().contains(currency);
}

int moneyTextWidth(const QFont &base, const QString &text) {
  int width = 0;
  for (const QFont &f : {base, moneyFont(base)}) {
    const QFontMetrics metrics(f);
    width = qMax(width, qMax(metrics.horizontalAdvance(text), metrics.boundingRect(text).width()));
  }
  return width;
}

void fitRegisterColumns(QTableWidget *table, int description) {
  auto *ledger = static_cast<LedgerTable *>(table);
  auto *header = new RegisterHeader(table);
  header->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
  header->setHighlightSections(false);
  header->setSectionsClickable(table->horizontalHeader()->sectionsClickable());
  header->setSortIndicatorShown(table->horizontalHeader()->isSortIndicatorShown());
  header->setStretchLastSection(false);
  header->setSectionResizeMode(QHeaderView::Interactive);
  table->setHorizontalHeader(header);

  const QFont cellFont = font();
  const QFontMetrics cells(cellFont);
  const QFontMetrics titles(header->headerFont());
  QFont boldFont = cellFont;
  boldFont.setBold(true);
  const QFontMetrics bold(boldFont);
  QList<int> minimums;
  QList<int> compact;
  const QStringList monetary = {QStringLiteral("Amount"), QStringLiteral("Cash Amount"),
                                QStringLiteral("Balance")};
  const int padding = 2 * px(5) + 4;
  auto textWidth = [](const QFontMetrics &metrics, const QString &text) {
    return qMax(metrics.horizontalAdvance(text), metrics.boundingRect(text).width());
  };
  for (int c = 0; c < table->columnCount(); ++c) {
    const QString title = table->horizontalHeaderItem(c) ? table->horizontalHeaderItem(c)->text() : QString();
    const bool flexible = c == description || title == QLatin1String("Notes");
    int width = textWidth(titles, title) + padding;
    if (c == 0)
      width = qMax(width, textWidth(bold, QStringLiteral("2026-12-28")) + padding);
    if (monetary.contains(title))
      width = qMax(width, moneyTextWidth(boldFont, QStringLiteral("$0,000.00")) + padding);
    int flexibleMinimum = width;
    for (int row = 0; row < table->rowCount(); ++row) {
      const auto *item = table->item(row, c);
      if (!item || item->data(Qt::CheckStateRole).isValid())
        continue;
      const QFontMetrics &metrics = item->data(kOpeningRole).toBool() ? bold : cells;
      // Money can be drawn in a different face (lining figures), which may be
      // wider or narrower than the text font; size for the wider one.
      const bool moneyCell = isMoneyCell(item);
      int content = moneyCell ? moneyTextWidth(item->data(kOpeningRole).toBool() ? boldFont : cellFont, item->text()) + padding
                              : textWidth(metrics, item->text()) + padding;
      // The opening label spans several columns.
      if (item->data(kOpeningRole).toBool() && c == 1)
        continue;
      if (item->data(kPreOpeningMarkerRole).toBool()) {
        const int marker = markerWidth(cellFont) + padding;
        flexibleMinimum = qMax(flexibleMinimum, marker);
        if (!item->text().isEmpty())
          content += markerWidth(cellFont) + cells.horizontalAdvance(QStringLiteral(" — "));
        else
          content = marker;
      }
      // Long free text may elide; keep it available as a tooltip.
      if (flexible) {
        if (item->data(kPreOpeningRole).toBool()) {
          if (!item->text().isEmpty())
            table->item(row, c)->setToolTip(item->text() + QLatin1Char('\n') + item->toolTip());
        } else {
          table->item(row, c)->setToolTip(item->text());
        }
        content = qMin(content, c == description ? px(220) : px(160));
        if (item->data(kPreOpeningMarkerRole).toBool())
          content = qMax(content, flexibleMinimum);
      }
      width = qMax(width, content);
    }
    minimums << qMax(width, table->horizontalHeader()->minimumSectionSize());
    // Description and Notes may shrink, but never below their header or the marker.
    if (flexible) {
      int lower = c == description ? qMax(flexibleMinimum, px(60)) : flexibleMinimum;
      compact << qMin(minimums.last(), lower);
    } else {
      compact << minimums.last();
    }
  }

  // Keep the combined opening-label columns wide enough for the whole label.
  const int opening = table->property("openingRow").isValid() ? table->property("openingRow").toInt() : -1;
  if (opening >= 0 && table->item(opening, 1)) {
    const int span = qMax(1, table->columnSpan(opening, 1));
    const int needed = textWidth(bold, table->item(opening, 1)->text()) + padding;
    for (QList<int> *list : {&minimums, &compact}) {
      int available = 0;
      for (int c = 1; c < 1 + span && c < list->size(); ++c)
        available += list->at(c);
      if (available < needed && description >= 1 && description < 1 + span)
        (*list)[description] += needed - available;
    }
    // The compact opening label may need less than the wider description beyond the span.
    for (int c = 0; c < minimums.size(); ++c)
      minimums[c] = qMax(minimums.at(c), compact.at(c));
  }
  ledger->setMinimums(minimums, compact, description);
}

void repolish(QWidget *widget) { resetStyle(widget); }

void markNegative(QWidget *widget, Cents amount) {
  widget->setProperty("negative", amount < 0);
  resetStyle(widget);
}

void LedgerDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const {
  QStyleOptionViewItem opt(option);
  initStyleOption(&opt, index);
  painter->save();
  const QRect r = opt.rect;
  const bool selected = opt.state.testFlag(QStyle::State_Selected);
  const bool preOpening = index.data(kPreOpeningRole).toBool();
  QColor background = kPaper;
  if (selected)
    background = kSelected;
  else if (preOpening)
    background = QColor(QStringLiteral("#f1dfc8"));
  else if (index.data(kOpeningRole).toBool())
    background = kPaperDark;
  else if (opt.backgroundBrush.style() != Qt::NoBrush)
    background = opt.backgroundBrush.color();
  painter->fillRect(r, background);

  const QVariant amount = index.data(kAmountRole);
  if (amount.isValid() || index.data(kMoneyTextRole).isValid() ||
      (!index.data(kPreOpeningMarkerRole).toBool() &&
       opt.text.contains(QRegularExpression(QStringLiteral("-?[$][0-9]"))))) {
    opt.font = moneyFont(opt.font);
    opt.fontMetrics = QFontMetrics(opt.font);
  }
  painter->setFont(opt.font);
  if ((index.flags() & Qt::ItemIsUserCheckable) && index.data(Qt::CheckStateRole).isValid()) {
    const int half = px(7);
    const QRect box(r.center().x() - half, r.center().y() - half, 2 * half, 2 * half);
    painter->setPen(QPen(kBlack, 1));
    painter->setBrush(kField);
    painter->drawRect(box);
    if (index.data(Qt::CheckStateRole).toInt() == Qt::Checked) {
      painter->setPen(QPen(kBlack, 2));
      painter->drawLine(box.left() + 3, box.center().y(), box.left() + 6, box.bottom() - 3);
      painter->drawLine(box.left() + 6, box.bottom() - 3, box.right() - 2, box.top() + 3);
    }
  } else {
    painter->setPen(preOpening ? kRed : amount.isValid() ? ink(amount.toLongLong()) : kBlack);
    const auto *view = qobject_cast<QWidget *>(parent());
    const bool compact = view && (view->objectName() == QLatin1String("bankEntries") ||
                                  view->objectName() == QLatin1String("brokerageEntries") ||
                                  view->objectName() == QLatin1String("creditCardEntries"));
    const int pad = compact ? px(5) : px(8);
    const QRect textRect = r.adjusted(pad, 0, -pad, 0);
    if (index.data(kPreOpeningMarkerRole).toBool()) {
      const int icon = markerIconSize();
      const double top = r.center().y() - icon / 2.0;
      const double left = textRect.left();
      painter->setRenderHint(QPainter::Antialiasing, true);
      painter->setPen(Qt::NoPen);
      painter->setBrush(kRed);
      painter->drawPolygon(QPolygonF({QPointF(left + icon / 2.0, top), QPointF(left + icon, top + icon),
                                      QPointF(left, top + icon)}));
      QPen mark(kPaper);
      mark.setWidthF(qMax(1.0, icon / 9.0));
      mark.setCapStyle(Qt::RoundCap);
      painter->setPen(mark);
      painter->drawLine(QPointF(left + icon / 2.0, top + icon * 0.38),
                        QPointF(left + icon / 2.0, top + icon * 0.66));
      painter->drawPoint(QPointF(left + icon / 2.0, top + icon * 0.82));
      painter->setRenderHint(QPainter::Antialiasing, false);
      painter->setPen(kRed);
      const QRect labelRect = textRect.adjusted(icon + px(5), 0, 0, 0);
      // The marker is always drawn in full; only the description can be shortened.
      painter->drawText(labelRect, Qt::AlignLeft | Qt::AlignVCenter, preOpeningMarker());
      if (!opt.text.isEmpty()) {
        const QRect rest = textRect.adjusted(markerWidth(opt.font), 0, 0, 0);
        if (rest.width() > opt.fontMetrics.horizontalAdvance(QStringLiteral(" — …"))) {
          const QString description = QStringLiteral(" — ") + opt.text;
          painter->drawText(rest, Qt::AlignLeft | Qt::AlignVCenter,
                            opt.fontMetrics.elidedText(description, Qt::ElideRight, rest.width()));
        }
      }
    } else {
    const QString text = opt.fontMetrics.elidedText(opt.text, opt.textElideMode, qMax(0, textRect.width()));
    painter->drawText(textRect, static_cast<int>(opt.displayAlignment), text);
    }
  }

  painter->setPen(kRule);
  painter->drawLine(r.bottomLeft(), r.bottomRight());
  if (index.column() == 0) {
    painter->setPen(kMargin);
    painter->drawLine(r.topRight(), r.bottomRight());
  }
  const QVariant accent = index.data(kAccentRole);
  if (accent.isValid())
    painter->fillRect(QRect(r.left(), r.top(), 5, r.height()), accent.value<QColor>());
  painter->restore();
}

void SidebarDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const {
  QStyledItemDelegate::paint(painter, option, index);
  const QVariant accent = index.data(kAccentRole);
  if (accent.isValid())
    painter->fillRect(QRect(option.rect.left(), option.rect.top(), 5, option.rect.height()), accent.value<QColor>());
}

} // namespace theme
} // namespace zledger
