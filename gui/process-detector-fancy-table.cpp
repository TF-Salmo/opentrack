#include "process-detector-fancy-table.hpp"

#include <QHeaderView>

void FancyTable::resizeEvent(QResizeEvent* e)
{
    QTableView::resizeEvent(e);
    int w = width();
    setContentsMargins(QMargins(0, 0, 0, 0));
    w -= 64;
    setColumnWidth(3, 32);
    setColumnWidth(0, w * 2 / 5);
    setColumnWidth(1, w * 3 / 10);
    setColumnWidth(2, w * 3 / 10);
    horizontalHeader()->setSectionResizeMode(QHeaderView::Fixed);
}

FancyTable::FancyTable(QWidget* parent) : QTableWidget(parent) {}
