#include "Theme.hpp"

#include <QApplication>
#include <QEvent>
#include <QFontDatabase>
#include <QFontInfo>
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
const QColor kRule("#d5ccb4");
const QColor kMargin("#e0b4a6");
const QColor kSelected("#e6d9b8");


// QTableWidget that continues the ruled lines below its last row.
class LedgerTable : public QTableWidget {
public:
  LedgerTable(int rows, int columns, QWidget *parent) : QTableWidget(rows, columns, parent) {}

protected:
  void paintEvent(QPaintEvent *event) override {
    QTableWidget::paintEvent(event);
    QPainter p(viewport());
    const QRect area = viewport()->rect();
    const int height = verticalHeader()->defaultSectionSize();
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

void resetStyle(QWidget *w) {
  w->style()->unpolish(w);
  w->style()->polish(w);
  w->update();
}

} // namespace

QColor ink(Cents amount) { return amount < 0 ? kRed : kBlack; }

QColor accountAccent(bool bank) { return QColor(bank ? QStringLiteral("#52748c") : QStringLiteral("#5d7d50")); }

QFont font() {
  QFont f(resolvedFamily(), 11);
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
QWidget#summaryPage, QWidget#bankPage, QWidget#brokeragePage {
  background-color: @paper;
}
QWidget { color: @ink; font-family: "@font"; font-size: 11pt; }
QToolBar {
  background-color: @dark;
  border: none;
  border-bottom: 2px solid #a39475;
  spacing: 4px;
  padding: 4px 8px;
}
QToolButton { background: transparent; border: 1px solid transparent; padding: 3px 9px; }
QToolButton:hover { background: @paper; border-color: #c4b695; }
QToolButton:pressed { background: #e6d9b8; }
QSplitter::handle { background: #cfc2a4; width: 1px; }

QListWidget#sidebar {
  background-color: #f0e7d0;
  border: none;
  border-right: 1px solid #cfc2a4;
  padding-top: 8px;
  outline: none;
}
QListWidget#sidebar::item { padding: 9px 12px; border-bottom: 1px solid @rule; }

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
  padding: 6px 4px;
}
QTableCornerButton::section { background-color: @dark; border: none; }

QLabel#accountHeader {
  border-bottom: 1px solid #c4b695;
  padding: 8px 12px;
}
QLabel#accountHeader[accountType="bank"] {
  background-color: @bank;
  border-left: 6px solid #52748c;
}
QLabel#accountHeader[accountType="brokerage"] {
  background-color: @brokerage;
  border-left: 6px solid #5d7d50;
}
QLabel#summaryHint, QLabel#quoteStatus, QLabel#accountNote { color: #665b48; font-style: italic; }
QLabel#summaryTotal {
  font-weight: bold;
  font-size: 14pt;
  border-top: 1px solid #8f8064;
  border-bottom: 3px double #8f8064;
  padding: 8px 6px;
}
QLabel#summaryTotal[negative="true"] { color: @red; }

QLineEdit {
  background-color: #fbf6e8;
  color: @ink;
  border: 1px solid #b9aa89;
  border-bottom: 2px solid #9e8e6d;
  padding: 5px 7px;
  selection-background-color: #e6d9b8;
  selection-color: @ink;
}
QLineEdit:focus { border-bottom: 2px solid #52748c; }
QPushButton {
  background-color: @dark;
  color: @ink;
  border: 1px solid #a89570;
  padding: 5px 14px;
  min-width: 60px;
}
QPushButton:hover { background-color: #e3d6b6; }
QPushButton:pressed { background-color: #d8c9a5; }
QPushButton:default { border-color: #6f6048; }
QPushButton:disabled { color: #857b68; background-color: @paper; border-color: #cfc2a4; }

QScrollBar:vertical { background: @paper; width: 12px; margin: 0; }
QScrollBar::handle:vertical { background: #c8b995; min-height: 24px; }
QScrollBar:horizontal { background: @paper; height: 12px; margin: 0; }
QScrollBar::handle:horizontal { background: #c8b995; min-width: 24px; }
QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; }
QToolTip { background-color: #fbf6e8; color: @ink; border: 1px solid #a89570; }
)");
  css.replace(QStringLiteral("@paper"), kPaper.name());
  css.replace(QStringLiteral("@dark"), kPaperDark.name());
  css.replace(QStringLiteral("@ink"), kBlack.name());
  css.replace(QStringLiteral("@red"), kRed.name());
  css.replace(QStringLiteral("@rule"), kRule.name());
  css.replace(QStringLiteral("@bank"), QLatin1String(kBankColor));
  css.replace(QStringLiteral("@brokerage"), QLatin1String(kBrokerageColor));
  css.replace(QStringLiteral("@font"), resolvedFamily());
  return css;
}

void apply(QApplication &app) {
  app.setPalette(palette());
  app.setFont(font());
  app.setStyleSheet(styleSheet());
}

void apply(QWidget *widget) {
  widget->setPalette(palette());
  widget->setFont(font());
  widget->setStyleSheet(styleSheet());
}

QString amountHtml(Cents amount) {
  return QStringLiteral("<span style='color:%1;'>%2</span>").arg(ink(amount).name(), formatCents(amount).toHtmlEscaped());
}

QTableWidget *createTable(const QStringList &headers, QWidget *parent) {
  auto *t = new LedgerTable(0, static_cast<int>(headers.size()), parent);
  t->setHorizontalHeaderLabels(headers);
  t->setShowGrid(false);
  t->setAlternatingRowColors(false);
  t->setFrameShape(QFrame::NoFrame);
  t->verticalHeader()->setDefaultSectionSize(32);
  t->verticalHeader()->setVisible(false);
  t->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
  t->horizontalHeader()->setHighlightSections(false);
  t->setItemDelegate(new LedgerDelegate(t));
  t->viewport()->setPalette(palette());
  return t;
}

void styleSidebar(QListWidget *sidebar) { sidebar->setItemDelegate(new SidebarDelegate(sidebar)); }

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
  QColor background = kPaper;
  if (selected)
    background = kSelected;
  else if (opt.backgroundBrush.style() != Qt::NoBrush)
    background = opt.backgroundBrush.color();
  painter->fillRect(r, background);

  const QVariant amount = index.data(kAmountRole);
  painter->setFont(opt.font);
  if ((index.flags() & Qt::ItemIsUserCheckable) && index.data(Qt::CheckStateRole).isValid()) {
    const QRect box(r.center().x() - 7, r.center().y() - 7, 14, 14);
    painter->setPen(QPen(kBlack, 1));
    painter->setBrush(kField);
    painter->drawRect(box);
    if (index.data(Qt::CheckStateRole).toInt() == Qt::Checked) {
      painter->setPen(QPen(kBlack, 2));
      painter->drawLine(box.left() + 3, box.center().y(), box.left() + 6, box.bottom() - 3);
      painter->drawLine(box.left() + 6, box.bottom() - 3, box.right() - 2, box.top() + 3);
    }
  } else {
    painter->setPen(amount.isValid() ? ink(amount.toLongLong()) : kBlack);
    const QRect textRect = r.adjusted(8, 0, -8, 0);
    const QString text = opt.fontMetrics.elidedText(opt.text, opt.textElideMode, qMax(0, textRect.width()));
    painter->drawText(textRect, static_cast<int>(opt.displayAlignment), text);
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
