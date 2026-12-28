#include "PortComboBox.h"
#include <QAbstractItemView>
#include <QLineEdit>
#include <QSignalBlocker>

PortComboBox::PortComboBox(PortEnumerator enumerate) : enumerate_(std::move(enumerate))
{
    setObjectName("portCombo");
    setEditable(true);
    setCompleter(nullptr);
    setInsertPolicy(NoInsert);
    lineEdit()->setObjectName("portEdit");
    view()->setMinimumWidth(320);
    auto selectPort = [this](int index) {
        if (index >= 0)
            setEditText(itemData(index, Qt::UserRole).toString());
    };
    connect(this, &QComboBox::currentIndexChanged, this, selectPort);
    connect(this, &QComboBox::activated, this, selectPort);
    auto initial = enumerate_();
    if (initial.ok)
        populate(initial.ports);
    loggedPorts_ = displayedPorts_;
}

void PortComboBox::populate(const std::vector<paf8::SerialPortInfo> &ports)
{
    auto edit = lineEdit();
    QSignalBlocker freeze(this), freezeText(edit);
    auto state = capture();
    clear();
    displayedPorts_.clear();
    for (auto &entry : ports)
    {
        auto port = QString::fromStdString(entry.port), label = QString::fromStdString(entry.description);
        displayedPorts_[port] = label;
        addItem(label.isEmpty() ? port : port + " · " + label, port);
    }
    setCurrentIndex(-1);
    restore(state);
}

PortComboBox::EditState PortComboBox::capture() const
{
    auto edit = lineEdit();
    return {edit->text(), edit->cursorPosition(), edit->selectionStart(), int(edit->selectedText().size())};
}

void PortComboBox::restore(const EditState &state)
{
    auto edit = lineEdit();
    const auto &[text, cursor, start, length] = state;
    edit->setText(text);
    if (start < 0)
        edit->setCursorPosition(cursor);
    else if (cursor == start)
        edit->setSelection(start + length, -length);
    else
        edit->setSelection(start, length);
}

void PortComboBox::hidePopup()
{
    QComboBox::hidePopup();
    if (popupState_ && lineEdit()->text() == popupState_->text)
    {
        QSignalBlocker freeze(this), freezeText(lineEdit());
        restore(*popupState_);
    }
    popupState_.reset();
}

void PortComboBox::showPopup()
{
    auto result = enumerate_();
    if (result.ok)
        populate(result.ports);
    // Qt can clear the selection when focus moves to the popup.
    popupState_ = capture();
    QComboBox::showPopup();
}

QStringList PortComboBox::refreshPortsWithLog()
{
    auto result = enumerate_();
    if (!result.ok)
        return {"串口枚举失败：" + QString::fromStdString(result.error)};
    populate(result.ports);
    QStringList messages;
    for (auto &[port, label] : displayedPorts_)
        if (!loggedPorts_.count(port))
            messages << "检测到新串口：" + port + (label.isEmpty() ? QString() : "（" + label + "）");
    for (auto &entry : loggedPorts_)
        if (!displayedPorts_.count(entry.first))
            messages << "串口已拔出：" + entry.first;
    loggedPorts_ = displayedPorts_;
    return messages;
}
