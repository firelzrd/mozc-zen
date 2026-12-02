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

#ifndef MOZC_GUI_DICTIONARY_TOOL_PRIORITY_DELEGATE_H_
#define MOZC_GUI_DICTIONARY_TOOL_PRIORITY_DELEGATE_H_

#include <QAbstractItemModel>
#include <QEvent>
#include <QHelpEvent>
#include <QModelIndex>
#include <QPainter>
#include <QStyleOptionViewItem>
#include <QStyledItemDelegate>
#include <QTableWidgetItem>
#include <QWidget>

#include "gui/dictionary_tool/entry_priority.h"

namespace mozc {
namespace gui {

// The priority column of the dictionary tool (Mozc Zen,
// docs/design_doc/zenz_learning.md §7.5), shown first with no header
// text. An entry's priority is the
// EntryPriority in its cell's Qt::UserRole, and the cell has no text: it
// shows an icon, drawn as vectors so that it stays sharp at any scale,
// whose shape tells the priority without its colour: 高 a thick red
// upward arrow, 中 a yellow diamond, 低 a thick blue downward arrow; a
// suppression word (its POS, in `pos_column`) a grey ×.
class PriorityDelegate : public QStyledItemDelegate {
 public:
  static constexpr int kPriorityRole = Qt::UserRole;
  // The column's sort key (EntryPrioritySortKey), set by SetSortKey.
  static constexpr int kSortKeyRole = Qt::UserRole + 1;

  PriorityDelegate(int pos_column, QString suppression_pos,
                   QObject* parent = nullptr);

  // A cell of the column for `priority`.
  static QTableWidgetItem* NewItem(EntryPriority priority);
  static EntryPriority PriorityOf(const QTableWidgetItem* item);
  // Sets the sort key of the cell `item` of a row whose POS is `pos`.
  void SetSortKey(QTableWidgetItem* item, const QString& pos) const;
  bool IsSuppression(const QModelIndex& index) const;

  void paint(QPainter* painter, const QStyleOptionViewItem& option,
             const QModelIndex& index) const override;
  // A click on the icon (no modifier, the left button) sets the next
  // priority (NextEntryPriority); nothing for a suppression word.
  bool editorEvent(QEvent* event, QAbstractItemModel* model,
                   const QStyleOptionViewItem& option,
                   const QModelIndex& index) override;
  // No tooltip or other popup on the column.
  bool helpEvent(QHelpEvent* event, QAbstractItemView* view,
                 const QStyleOptionViewItem& option,
                 const QModelIndex& index) override;
  // Not edited as text.
  QWidget* createEditor(QWidget* parent, const QStyleOptionViewItem& option,
                        const QModelIndex& index) const override;

 private:
  const int pos_column_;
  const QString suppression_pos_;
};

}  // namespace gui
}  // namespace mozc

#endif  // MOZC_GUI_DICTIONARY_TOOL_PRIORITY_DELEGATE_H_
