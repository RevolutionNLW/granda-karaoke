#include "RefineTimingDialog.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>

using namespace maker;

namespace {

enum Column { Use, Line, Words, Now, After, Change, Note, Columns };

bool hasTime(const LyricLine& line)
{
    return line.startMs >= 0 && line.endMs > line.startMs;
}

QString seconds(qint64 ms)
{
    return QStringLiteral("%1%2 s").arg(ms < 0 ? QStringLiteral("−") : QStringLiteral("+"))
        .arg(QString::number(std::abs(ms) / 1000.0, 'f', 2));
}

} // namespace

QString RefineTimingDialog::timeText(qint64 ms)
{
    if (ms < 0)
        return QStringLiteral("—");
    return QStringLiteral("%1:%2.%3")
        .arg(ms / 60000)
        .arg((ms / 1000) % 60, 2, 10, QLatin1Char('0'))
        .arg((ms / 10) % 100, 2, 10, QLatin1Char('0'));
}

RefineTimingDialog::RefineTimingDialog(QList<RefinedLine> proposal, QList<int> chosenLines, QWidget* parent)
    : QDialog(parent)
    , m_proposal(std::move(proposal))
    , m_chosenLines(std::move(chosenLines))
{
    setWindowTitle(tr("Refine Timing Automatically"));
    setObjectName(QStringLiteral("refineTiming"));
    auto* layout = new QVBoxLayout(this);
    auto* intro = new QLabel(tr("The words were timed to the singing again. Here is what would change. Nothing is "
                                "changed until you choose Use the Ticked Changes, and you can undo it afterwards."),
                             this);
    intro->setWordWrap(true);
    layout->addWidget(intro);

    m_table = new QTableWidget(0, Columns, this);
    m_table->setObjectName(QStringLiteral("refineLines"));
    m_table->setHorizontalHeaderLabels(
        {tr("Use"), tr("Line"), tr("Words"), tr("Starts now"), tr("Would start"), tr("Change"), tr("Note")});
    m_table->verticalHeader()->hide();
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(Words, QHeaderView::Stretch);
    layout->addWidget(m_table, 1);

    m_handSet = new QCheckBox(tr("Also change the lines I set by hand"), this);
    m_handSet->setObjectName(QStringLiteral("refineHandSet"));
    layout->addWidget(m_handSet);
    m_onlyChosen = new QCheckBox(this);
    m_onlyChosen->setObjectName(QStringLiteral("refineOnlyChosen"));
    // Choosing more than one line in the editor first: only those, by default.
    m_onlyChosen->setChecked(m_chosenLines.size() > 1);
    m_onlyChosen->setText(m_chosenLines.size() == 1 ? tr("Only the chosen line (line %1)").arg(m_chosenLines.first() + 1)
                                                    : tr("Only the %1 chosen lines").arg(m_chosenLines.size()));
    m_onlyChosen->setVisible(!m_chosenLines.isEmpty());
    layout->addWidget(m_onlyChosen);

    m_summary = new QLabel(this);
    m_summary->setObjectName(QStringLiteral("refineSummary"));
    m_summary->setWordWrap(true);
    layout->addWidget(m_summary);

    auto* buttons = new QDialogButtonBox(this);
    m_use = buttons->addButton(tr("Use the Ticked Changes"), QDialogButtonBox::AcceptRole);
    m_use->setObjectName(QStringLiteral("refineUse"));
    QPushButton* keep = buttons->addButton(tr("Keep the Timing as It Is"), QDialogButtonBox::RejectRole);
    keep->setObjectName(QStringLiteral("refineKeep"));
    keep->setDefault(true);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);

    connect(m_handSet, &QCheckBox::toggled, this, &RefineTimingDialog::resetTicks);
    connect(m_onlyChosen, &QCheckBox::toggled, this, &RefineTimingDialog::resetTicks);
    connect(m_table, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* item) {
        if (m_filling || item->column() != Use)
            return;
        const int row = item->row();
        if (row >= 0 && row < m_proposal.size())
            m_proposal[row].chosen = tickable(row) && item->checkState() == Qt::Checked;
        updateSummary();
    });

    fill();
    resetTicks();
    resize(900, 560);
}

bool RefineTimingDialog::tickable(int row) const
{
    if (row < 0 || row >= m_proposal.size())
        return false;
    const RefinedLine& r = m_proposal[row];
    if (r.kind != RefinedLine::Kind::Better && r.kind != RefinedLine::Kind::HandSet)
        return false;
    return !m_onlyChosen->isChecked() || m_chosenLines.contains(r.line);
}

void RefineTimingDialog::fill()
{
    m_filling = true;
    m_table->setRowCount(int(m_proposal.size()));
    for (int row = 0; row < m_proposal.size(); ++row) {
        const RefinedLine& r = m_proposal[row];
        auto* use = new QTableWidgetItem;
        m_table->setItem(row, Use, use);
        m_table->setItem(row, Line, new QTableWidgetItem(QString::number(r.line + 1)));
        m_table->setItem(row, Words, new QTableWidgetItem(r.before.text()));
        m_table->setItem(row, Now, new QTableWidgetItem(hasTime(r.before) ? timeText(r.before.startMs) : tr("no time")));
        QString after;
        QString change;
        QString note;
        switch (r.kind) {
        case RefinedLine::Kind::Better:
        case RefinedLine::Kind::HandSet:
            after = timeText(r.after.startMs);
            if (r.moveMs < 0) {
                change = tr("gets a time");
            } else {
                change = r.after.startMs != r.before.startMs ? seconds(r.after.startMs - r.before.startMs)
                                                             : tr("start kept");
                if (r.moveMs > std::abs(r.after.startMs - r.before.startMs) + kSameTimingMs)
                    change += tr("; words up to %1 s").arg(QString::number(r.moveMs / 1000.0, 'f', 2));
            }
            note = r.kind == RefinedLine::Kind::HandSet ? tr("You set this line by hand") : tr("Better timing found");
            break;
        case RefinedLine::Kind::Same:
            after = timeText(r.after.startMs);
            note = tr("Already right");
            break;
        case RefinedLine::Kind::NotSure:
            note = tr("Not sure: left as it is (check it by ear)");
            break;
        }
        m_table->setItem(row, After, new QTableWidgetItem(after));
        m_table->setItem(row, Change, new QTableWidgetItem(change));
        m_table->setItem(row, Note, new QTableWidgetItem(note));
    }
    m_filling = false;
}

void RefineTimingDialog::resetTicks()
{
    m_filling = true;
    for (int row = 0; row < m_proposal.size(); ++row) {
        RefinedLine& r = m_proposal[row];
        const bool can = tickable(row);
        r.chosen = can
                   && (r.kind == RefinedLine::Kind::Better
                       || (r.kind == RefinedLine::Kind::HandSet && m_handSet->isChecked()));
        QTableWidgetItem* use = m_table->item(row, Use);
        use->setFlags(can ? Qt::ItemIsEnabled | Qt::ItemIsUserCheckable | Qt::ItemIsSelectable
                          : Qt::ItemIsSelectable);
        if (can)
            use->setCheckState(r.chosen ? Qt::Checked : Qt::Unchecked);
        else
            use->setData(Qt::CheckStateRole, QVariant());
    }
    m_filling = false;
    updateSummary();
}

bool RefineTimingDialog::setTicked(int line, bool ticked)
{
    for (int row = 0; row < m_proposal.size(); ++row) {
        if (m_proposal[row].line != line)
            continue;
        if (!tickable(row))
            return false;
        m_table->item(row, Use)->setCheckState(ticked ? Qt::Checked : Qt::Unchecked);
        return true;
    }
    return false;
}

void RefineTimingDialog::updateSummary()
{
    int better = 0;
    int same = 0;
    int handSet = 0;
    int notSure = 0;
    for (const RefinedLine& r : std::as_const(m_proposal)) {
        switch (r.kind) {
        case RefinedLine::Kind::Better: ++better; break;
        case RefinedLine::Kind::Same: ++same; break;
        case RefinedLine::Kind::HandSet: ++handSet; break;
        case RefinedLine::Kind::NotSure: ++notSure; break;
        }
    }
    QStringList parts;
    parts << tr("%1 line(s) ticked to change.").arg(tickedCount());
    parts << tr("Better timing found for %1 line(s); %2 already right.").arg(better).arg(same);
    if (handSet > 0)
        parts << tr("%1 line(s) you set by hand would move: kept unless you tick them.").arg(handSet);
    if (notSure > 0)
        parts << tr("%1 line(s) could not be timed with confidence: they are left as they are.").arg(notSure);
    m_summary->setText(parts.join(QLatin1Char(' ')));
    m_use->setEnabled(tickedCount() > 0);
}

QList<RefinedLine> RefineTimingDialog::proposal() const
{
    return m_proposal;
}

int RefineTimingDialog::tickedCount() const
{
    return int(std::count_if(m_proposal.cbegin(), m_proposal.cend(), [](const RefinedLine& r) { return r.chosen; }));
}
