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
inline QString preOpeningMarker() { return QStringLiteral("Not in balance"); }

QColor ink(Cents amount);
QColor accountAccent(bool bank);
QColor accountAccent(AccountType type);
QFont font();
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
