#pragma once
#include "home_data.hpp"
#include <QAbstractTableModel>
#include <QPointer>
#include <QSet>
class QTableView;

namespace ktc::home {
class Tasks final:public QAbstractTableModel {
public:
    explicit Tasks(bool compact,QObject *parent=nullptr):QAbstractTableModel(parent),compact_(compact) {}
    void refresh(QList<Row> rows);
    [[nodiscard]] int rowCount(const QModelIndex &parent={}) const override;
    [[nodiscard]] int columnCount(const QModelIndex &parent={}) const override;
    [[nodiscard]] QVariant data(const QModelIndex &index,int role) const override;
    [[nodiscard]] QVariant headerData(int section,Qt::Orientation orientation,int role) const override;
    void sort(int column,Qt::SortOrder order) override;
    void filter(const QString &term);
    QTableView *table();
    [[nodiscard]] QList<Target> selection() const;
    [[nodiscard]] int matches() const {return matches_;}
    void toggle(int row);
private:
    void rebuild();
    QList<Target> targets(int row) const;
    QList<Row> rows_,visible_;
    QHash<QString,QList<Row>> groups_;
    QSet<QString> expanded_;
    QPointer<QTableView> table_;
    int matches_=0;
    QString term_;
    bool compact_;
    int column_=1;
    Qt::SortOrder order_=Qt::DescendingOrder;
};
QString transfer(double bytesPerSecond);
}
