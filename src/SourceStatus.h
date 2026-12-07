#pragma once

#include "source/SourceRunner.h"

#include <cellui/ModalDialog.h>
#include <cellui/ScrollBody.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// The data source adapters and whether each is working, as a table: one row an adapter.
//   working   its last load came back without an error and it has said nothing since
//   trouble   its last load threw, or it said something after its last good load
//   waiting   it has not finished a load yet
struct SourceStatusTable {
  enum Column { SOURCE, STATE, LOADED, DATASETS, DETAIL, COLUMN_COUNT };
  struct Row {
    std::string cells[COLUMN_COUNT];
    const char * state = "waiting";  // the same as cells[STATE]
  };
  std::vector<Row> rows;
  static const char * heading(Column);
};
// `now` is UTC seconds, for "12 s ago". DETAIL is the error, or else the last message and when it was said.
SourceStatusTable buildSourceStatusTable(const std::vector<SourceRunner::Status> & statuses, int64_t now);
// "working", "trouble" or "waiting".
const char * sourceState(const SourceRunner::Status & status);

// A modal that shows a SourceStatusTable: a heading row that stays and the rows scrolling under it. Escape closes it.
class SourceStatusModal : public cellui::ModalDialog {
 public:
  SourceStatusModal(cellui::Widget & root, cellui::Plane & screen, cellui::EventLoop & loop, SourceStatusTable table);

  // The heading and the rows as text, columns two spaces apart, as wide as the last layout made them.
  std::vector<std::string> lines() const;

  bool wantsNativeSelection() const override { return true; }

 protected:
  void layout(cellui::Plane & screen, int rows, int cols) override;
  void keyDown(const cellui::KeyDown & e) override;
  void wheel(const cellui::Wheel & e) override;
  void mouseDown(const cellui::MouseDown & e) override;
  void mouseMove(const cellui::MouseMove & e) override;
  void mouseUp(const cellui::MouseUp & e) override;
  bool animating() const override { return body_.animating(); }
  void close() override {
    body_.close();
    plane_.reset();
  }

 private:
  // Each column as wide as its widest cell, the detail taking what is left of `inner` (and at most what it needs).
  void fitColumns(int inner);
  void scrollBy(int delta);

  SourceStatusTable table_;
  int widths_[SourceStatusTable::COLUMN_COUNT] = {};
  int body_rows_ = 1;
  cellui::ScrollBody body_;
  std::unique_ptr<cellui::Plane> plane_;
};
