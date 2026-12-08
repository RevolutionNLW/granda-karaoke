#pragma once

#include "maker/VoiceTiming.h"

#include <QDialog>
#include <QList>

class QCheckBox;
class QLabel;
class QPushButton;
class QTableWidget;

// "Refine Timing Automatically": what the song's timing would become, line
// by line, next to what it is now, before anything is changed. Lines with a
// better timing are ticked; lines set by hand are not (unless asked); lines
// already right, or that could not be timed with confidence, cannot be
// ticked. Nothing is changed here: the Song Maker applies the ticked lines
// (one change, undone with Undo).
class RefineTimingDialog : public QDialog {
    Q_OBJECT

public:
    // chosenLines: the lines chosen in the editor (offered as "only these").
    RefineTimingDialog(QList<maker::RefinedLine> proposal, QList<int> chosenLines, QWidget* parent = nullptr);

    // The proposal, with `chosen` as ticked.
    QList<maker::RefinedLine> proposal() const;
    int tickedCount() const;

    // For tests.
    QTableWidget* table() const { return m_table; }
    QCheckBox* handSetChoice() const { return m_handSet; }
    QCheckBox* onlyChosenChoice() const { return m_onlyChosen; }
    QPushButton* useButton() const { return m_use; }
    QLabel* summaryLabel() const { return m_summary; }
    // Ticks or unticks a line (if it can be).
    bool setTicked(int line, bool ticked);

    // Time as shown here (to a hundredth of a second).
    static QString timeText(qint64 ms);

private:
    void fill();
    void resetTicks();
    void updateSummary();
    bool tickable(int row) const;

    QList<maker::RefinedLine> m_proposal;
    QList<int> m_chosenLines;
    QTableWidget* m_table = nullptr;
    QCheckBox* m_handSet = nullptr;
    QCheckBox* m_onlyChosen = nullptr;
    QLabel* m_summary = nullptr;
    QPushButton* m_use = nullptr;
    bool m_filling = false;
};
