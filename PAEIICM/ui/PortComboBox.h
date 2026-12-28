#pragma once
#include "SerialTransport.h"
#include <QComboBox>
#include <functional>
#include <optional>

using PortEnumerator = std::function<paf8::PortEnumResult()>;

class PortComboBox final : public QComboBox
{
  public:
    explicit PortComboBox(PortEnumerator enumerate = paf8::enumerateSerialPorts);
    void showPopup() override;
    void hidePopup() override;
    QStringList refreshPortsWithLog();

  private:
    void populate(const std::vector<paf8::SerialPortInfo> &ports);
    struct EditState
    {
        QString text;
        int cursor, start, length;
    };
    EditState capture() const;
    void restore(const EditState &);
    std::optional<EditState> popupState_;
    PortEnumerator enumerate_;
    std::map<QString, QString> displayedPorts_, loggedPorts_;
};
