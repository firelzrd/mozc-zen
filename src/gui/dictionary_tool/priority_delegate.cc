// Copyright 2026, Masahito Suzuki.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of the copyright holder nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#include "gui/dictionary_tool/priority_delegate.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QColor>
#include <QMouseEvent>
#include <QPainterPath>
#include <QPen>
#include <QPointF>
#include <QPolygonF>
#include <QRectF>
#include <QStyle>
#include <algorithm>
#include <initializer_list>
#include <utility>

#include "gui/dictionary_tool/entry_priority.h"
#include "protocol/user_dictionary_storage.pb.h"

namespace mozc {
namespace gui {
namespace {

using Entry = user_dictionary::UserDictionary::Entry;

// A cell that sorts by its sort key (the cells have no text).
class PriorityItem : public QTableWidgetItem {
 public:
  PriorityItem() : QTableWidgetItem(QTableWidgetItem::UserType) {}

  QTableWidgetItem* clone() const override { return new PriorityItem(*this); }

  bool operator<(const QTableWidgetItem& other) const override {
    return data(PriorityDelegate::kSortKeyRole).toInt() <
           other.data(PriorityDelegate::kSortKeyRole).toInt();
  }
};

// The rectangle of the icon in a cell: a square of 60% of the cell's
// height, centred.
QRectF IconRect(const QRectF& cell) {
  const qreal side = std::min(cell.width(), cell.height()) * 0.6;
  return QRectF(cell.center().x() - side / 2, cell.center().y() - side / 2,
                side, side);
}

// `points` in the unit square, mapped into `r`.
QPolygonF Polygon(const QRectF& r,
                  std::initializer_list<std::pair<qreal, qreal>> points) {
  QPolygonF polygon;
  for (const auto& [x, y] : points) {
    polygon << QPointF(r.left() + x * r.width(), r.top() + y * r.height());
  }
  return polygon;
}

void DrawFilled(QPainter* painter, const QPolygonF& polygon,
                const QColor& fill, const QColor& outline) {
  painter->setPen(QPen(outline, 1.0, Qt::SolidLine, Qt::RoundCap,
                       Qt::RoundJoin));
  painter->setBrush(fill);
  painter->drawPolygon(polygon);
}

}  // namespace

PriorityDelegate::PriorityDelegate(int pos_column, QString suppression_pos,
                                   QObject* parent)
    : QStyledItemDelegate(parent),
      pos_column_(pos_column),
      suppression_pos_(std::move(suppression_pos)) {}

QTableWidgetItem* PriorityDelegate::NewItem(const EntryPriority priority) {
  QTableWidgetItem* item = new PriorityItem;
  item->setData(kPriorityRole, static_cast<int>(priority));
  item->setData(kSortKeyRole, EntryPrioritySortKey(priority, false));
  // Selectable, not edited as text.
  item->setFlags(Qt::ItemIsSelectable | Qt::ItemIsEnabled);
  return item;
}

EntryPriority PriorityDelegate::PriorityOf(const QTableWidgetItem* item) {
  if (item == nullptr) return Entry::MEDIUM;
  const int value = item->data(kPriorityRole).toInt();
  return Entry::Priority_IsValid(value) ? static_cast<EntryPriority>(value)
                                        : Entry::MEDIUM;
}

void PriorityDelegate::SetSortKey(QTableWidgetItem* item,
                                  const QString& pos) const {
  item->setData(kSortKeyRole, EntryPrioritySortKey(PriorityOf(item),
                                                   pos == suppression_pos_));
}

bool PriorityDelegate::IsSuppression(const QModelIndex& index) const {
  return index.sibling(index.row(), pos_column_).data().toString() ==
         suppression_pos_;
}

void PriorityDelegate::paint(QPainter* painter,
                             const QStyleOptionViewItem& option,
                             const QModelIndex& index) const {
  // The cell's background (selection, alternating rows) as for the others.
  QStyleOptionViewItem opt = option;
  initStyleOption(&opt, index);
  opt.text.clear();
  const QWidget* widget = option.widget;
  QStyle* style = widget != nullptr ? widget->style() : QApplication::style();
  style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, widget);

  const QRectF r = IconRect(QRectF(option.rect));
  painter->save();
  painter->setRenderHint(QPainter::Antialiasing, true);
  if (IsSuppression(index)) {
    // A grey ×.
    const qreal inset = r.width() * 0.12;
    const QRectF x = r.adjusted(inset, inset, -inset, -inset);
    painter->setPen(QPen(QColor(0x80, 0x80, 0x80), r.width() * 0.2,
                         Qt::SolidLine, Qt::RoundCap));
    painter->drawLine(x.topLeft(), x.bottomRight());
    painter->drawLine(x.topRight(), x.bottomLeft());
  } else {
    switch (static_cast<EntryPriority>(index.data(kPriorityRole).toInt())) {
      case Entry::HIGH:  // a thick red upward arrow
        DrawFilled(painter,
                   Polygon(r, {{0.5, 0.0},
                               {1.0, 0.5},
                               {0.7, 0.5},
                               {0.7, 1.0},
                               {0.3, 1.0},
                               {0.3, 0.5},
                               {0.0, 0.5}}),
                   QColor(0xe0, 0x30, 0x30), QColor(0xa0, 0x10, 0x10));
        break;
      case Entry::LOW:  // a thick blue downward arrow
        DrawFilled(painter,
                   Polygon(r, {{0.5, 1.0},
                               {1.0, 0.5},
                               {0.7, 0.5},
                               {0.7, 0.0},
                               {0.3, 0.0},
                               {0.3, 0.5},
                               {0.0, 0.5}}),
                   QColor(0x20, 0x70, 0xe0), QColor(0x10, 0x48, 0xa0));
        break;
      case Entry::MEDIUM:
      default:  // a yellow diamond
        DrawFilled(painter,
                   Polygon(r, {{0.5, 0.0}, {1.0, 0.5}, {0.5, 1.0},
                               {0.0, 0.5}}),
                   QColor(0xf5, 0xc5, 0x18), QColor(0xb0, 0x88, 0x00));
        break;
    }
  }
  painter->restore();
}

bool PriorityDelegate::editorEvent(QEvent* event, QAbstractItemModel* model,
                                   const QStyleOptionViewItem& option,
                                   const QModelIndex& index) {
  if (event->type() != QEvent::MouseButtonRelease) return false;
  const QMouseEvent* mouse = static_cast<const QMouseEvent*>(event);
  if (mouse->button() != Qt::LeftButton ||
      mouse->modifiers() != Qt::NoModifier ||
      !option.rect.contains(mouse->position().toPoint()) ||
      IsSuppression(index)) {
    return false;
  }
  const int value = index.data(kPriorityRole).toInt();
  const EntryPriority priority = Entry::Priority_IsValid(value)
                                     ? static_cast<EntryPriority>(value)
                                     : Entry::MEDIUM;
  model->setData(index, static_cast<int>(NextEntryPriority(priority)),
                 kPriorityRole);
  return true;
}

bool PriorityDelegate::helpEvent(QHelpEvent* event, QAbstractItemView* view,
                                 const QStyleOptionViewItem& option,
                                 const QModelIndex& index) {
  event->accept();
  return true;  // shown: nothing
}

QWidget* PriorityDelegate::createEditor(QWidget* parent,
                                        const QStyleOptionViewItem& option,
                                        const QModelIndex& index) const {
  return nullptr;
}

}  // namespace gui
}  // namespace mozc
