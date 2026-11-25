import QtQuick
import QtQuick.Controls as Controls
import QtQuick.Layouts

FocusScope {
    id: root

    required property string heading
    required property string subtitle
    required property string body
    required property string denyLabel
    required property string grantLabel
    required property string iconName
    required property var choices
    property bool cleared: false

    signal approved(var selections)
    signal denied
    signal canceled

    focus: true
    Keys.onEscapePressed: event => {
        if (!root.cleared) {
            root.canceled();
            event.accepted = true;
        }
    }

    component ChoiceRow: ColumnLayout {
        id: choiceRow

        required property var modelData
        readonly property bool isToggle: modelData.values.length === 0
        readonly property string selection: choiceRow.isToggle ? String(checkbox.checked) : combo.currentValue

        Layout.fillWidth: true

        Controls.CheckBox {
            id: checkbox

            visible: choiceRow.isToggle
            text: choiceRow.modelData.label
            checked: choiceRow.modelData.checked
        }

        Controls.Label {
            visible: combo.visible
            text: choiceRow.modelData.label
            textFormat: Text.PlainText
        }

        Controls.ComboBox {
            id: combo

            visible: !choiceRow.isToggle
            Accessible.name: choiceRow.modelData.label
            model: choiceRow.modelData.values
            textRole: "label"
            valueRole: "id"
            popup.popupType: Controls.Popup.Item
            currentIndex: choiceRow.modelData.selected
        }
    }

    Controls.Pane {
        anchors.fill: parent
        visible: !root.cleared
        enabled: !root.cleared
        padding: 20

        ColumnLayout {
            anchors.fill: parent
            spacing: 12

            Controls.ScrollView {
                Layout.fillWidth: true
                Layout.fillHeight: true
                contentWidth: availableWidth
                clip: true

                ColumnLayout {
                    width: parent.width
                    spacing: 10

                    Controls.ToolButton {
                        visible: root.iconName.length > 0
                        icon.name: root.iconName
                        focusPolicy: Qt.NoFocus
                        background: null
                        Accessible.ignored: true
                    }

                    Controls.Label {
                        Layout.fillWidth: true
                        text: root.heading
                        textFormat: Text.PlainText
                        wrapMode: Text.WrapAnywhere
                        font.bold: true
                    }

                    Controls.Label {
                        Layout.fillWidth: true
                        visible: text.length > 0
                        text: root.subtitle
                        textFormat: Text.PlainText
                        wrapMode: Text.WrapAnywhere
                    }

                    Controls.Label {
                        Layout.fillWidth: true
                        visible: text.length > 0
                        text: root.body
                        textFormat: Text.PlainText
                        wrapMode: Text.WrapAnywhere
                    }

                    Repeater {
                        id: choices

                        model: root.choices
                        delegate: ChoiceRow {}
                    }
                }
            }

            RowLayout {
                Layout.alignment: Qt.AlignRight

                Controls.Button {
                    focus: true
                    text: root.denyLabel || qsTr("Deny")
                    onClicked: root.denied()
                }

                Controls.Button {
                    highlighted: true
                    text: root.grantLabel || qsTr("Allow")
                    onClicked: {
                        const selections = [];
                        for (let i = 0; i < choices.count; ++i) {
                            const choice = choices.itemAt(i) as ChoiceRow;
                            selections.push(choice.selection);
                        }
                        root.approved(selections);
                    }
                }
            }
        }
    }
}
