#pragma once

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

namespace theme {

// Data roles used by the ledger delegate.
inline constexpr int kAmountRole = Qt::UserRole + 1; // Cents
inline constexpr int kAccentRole = Qt::UserRole + 2; // QColor of a left stripe

QColor ink(Cents amount);
QColor accountAccent(bool bank);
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
void styleSidebar(QListWidget *sidebar);

} // namespace theme
} // namespace zledger
