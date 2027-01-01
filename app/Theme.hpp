#pragma once

#include "Model.hpp"
#include "Money.hpp"

#include <QColor>
#include <QFont>
#include <QPalette>
#include <QStyledItemDelegate>

class QApplication;
class QListWidget;
class QTableWidget;
class QTableWidgetItem;
class QWidget;

namespace zledger {

// Muted accent bands; the account pages themselves stay cream.
inline constexpr const char *kBankColor = "#d9e1df";      // muted blue-gray
inline constexpr const char *kBrokerageColor = "#dce2c8"; // muted sage
inline constexpr const char *kCreditCardColor = "#ead9c4"; // muted tan

namespace theme {

// Data roles used by the ledger delegate.
inline constexpr int kAmountRole = Qt::UserRole + 1; // Cents
inline constexpr int kAccentRole = Qt::UserRole + 2; // QColor of a left stripe

enum class FontSize { Small = 0, Medium = 1, Large = 2 };

// One scale factor for the application font and every ledger theme metric.
FontSize fontSize();
double scaleFactor();
int scaled(int pixels);
// Shared by table rows and the ruled lines drawn below the last row.
int rowHeight();

// Loads the saved preference. Called at startup before any window is shown.
void loadFontSize();
// Saves the preference (clamped to Small..Large) and restyles existing windows.
void setFontSize(FontSize size);
void stepFontSize(int steps);

inline constexpr int kPreOpeningRole = Qt::UserRole + 3;
inline constexpr int kOpeningRole = Qt::UserRole + 4;
// Marks the description cell that shows the short pre-opening marker.
inline constexpr int kPreOpeningMarkerRole = Qt::UserRole + 5;
// Marks a table cell that shows money but is not colored by kAmountRole, so it
// is drawn with the money figures too.
inline constexpr int kMoneyTextRole = Qt::UserRole + 6;
inline QString preOpeningMarker() { return QStringLiteral("Not in balance"); }

QColor ink(Cents amount);
QColor accountAccent(bool bank);
QColor accountAccent(AccountType type);
QFont font();
// The font for money amounts: the same typeface with lining, tabular figures.
// Qt 6.7 and newer turn on the OpenType lnum and tnum features. Older Qt (and
// ZLEDGER_FORCE_MONEY_FONT_FALLBACK=1, for testing) cannot, so a face whose
// default figures are old-style is replaced for money only: EB Garamond by the
// bundled lining/tabular variant "zledger Figures", any other old-style face by
// a lining-figure serif. Faces whose default figures are already lining keep
// their typeface unchanged.
QFont moneyFont();
QFont moneyFont(const QFont &base);
// True when the delegate draws this cell with moneyFont(): money roles, or
// text that contains a currency amount.
bool isMoneyCell(const QTableWidgetItem *item);
// Width of text as the wider of the given font and its money font, so a
// money column fits the text whichever of the two is wider.
int moneyTextWidth(const QFont &base, const QString &text);
// True when moneyFont() can return a different family than font().
bool moneyFontUsesFallback();
// Draws a label, line edit, or other widget's text with moneyFont().
void applyMoneyFont(QWidget *widget);
QPalette palette();
QString styleSheet();

void apply(QApplication &app);
void apply(QWidget *widget);

// HTML fragment for an amount inside a rich-text label.
QString amountHtml(Cents amount);

// Paints faint horizontal rules, a faint red margin, and amounts in red or
// black ink (including when the row is selected).
class LedgerDelegate : public QStyledItemDelegate {
public:
  explicit LedgerDelegate(QObject *parent = nullptr) : QStyledItemDelegate(parent) {}
  void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override;
};

class SidebarDelegate : public QStyledItemDelegate {
public:
  explicit SidebarDelegate(QObject *parent = nullptr) : QStyledItemDelegate(parent) {}
  void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override;
};

QTableWidget *createTable(const QStringList &headers, QWidget *parent);
// Size register columns from their fonts and contents. Extra width goes to
// Description and Notes; narrower windows scroll horizontally instead of clipping.
void fitRegisterColumns(QTableWidget *table, int description);
void markNegative(QWidget *widget, Cents amount);
void repolish(QWidget *widget);
void styleSidebar(QListWidget *sidebar);

} // namespace theme
} // namespace zledger
