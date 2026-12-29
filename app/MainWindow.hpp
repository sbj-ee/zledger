#pragma once

#include "Database.hpp"
#include "QuoteService.hpp"
#include "Valuation.hpp"

#include <QMainWindow>

class QLabel;
class QListWidget;
class QStackedWidget;
class QTableWidget;

namespace zledger {

// One window: a read-only Summary page (the main screen) and one page per
// account, reached from the sidebar. Bank and brokerage pages use different
// colors.
class MainWindow : public QMainWindow {
  Q_OBJECT
public:
  MainWindow(Database &db, QuoteService &quotes, QWidget *parent = nullptr);

  void refresh();
  void showSummary();
  void showAccount(qint64 accountId);

  // Exposed for GUI tests.
  QStackedWidget *pages() const { return m_pages; }
  QTableWidget *summaryTable() const { return m_summaryTable; }
  QLabel *summaryTotal() const { return m_total; }
  QListWidget *sidebar() const { return m_sidebar; }

signals:
  void lockRequested();

private:
  QWidget *buildSummaryPage();
  QWidget *buildAccountPage(const Account &a);

  Database &m_db;
  QuoteService &m_quotes;
  QListWidget *m_sidebar = nullptr;
  QStackedWidget *m_pages = nullptr;
  QTableWidget *m_summaryTable = nullptr;
  QLabel *m_total = nullptr;
  QLabel *m_quoteStatus = nullptr;
};

// Page colors (proposal; Stephen asked only that the two types differ).
inline constexpr const char *kBankColor = "#e3f0fb";      // light blue
inline constexpr const char *kBrokerageColor = "#e6f4e6"; // light green

} // namespace zledger
