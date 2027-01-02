pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as Controls
import Holonight.Core
import Holonight.Controls
import Holonight.FileBrowser.Preview
import HolonightPortal.Private

HnApplicationWindow {
    id: root
    required property AppChooser controller
    readonly property bool narrow: width < 740
    readonly property real gap: HnMetrics.internalSpacing(HnControlSize.Normal)
    readonly property real inset: HnMetrics.horizontalPadding(HnControlSize.Normal) + gap
    readonly property string fallbackIcon: "qrc:/qt/qml/Holonight/Controls/assets/generic-file.svg"
    title: qsTr("Open With")
    flags: Qt.Dialog
    width: Math.min(1040, Screen.desktopAvailableWidth - 32)
    height: Math.min(740, Screen.desktopAvailableHeight - 32)
    minimumWidth: 320
    minimumHeight: 280
    onClosing: controller.cancel()

    Shortcut {
        sequence: "Escape"
        onActivated: root.controller.cancel()
    }
    Shortcut {
        sequence: "Ctrl+F"
        onActivated: {
            search.forceActiveFocus(Qt.ShortcutFocusReason);
            search.selectAll();
        }
    }
    readonly property string selectedId: controller.selected
    onSelectedIdChanged: always.checked = false

    component AppRow: Item {
        id: groupRow
        required property int index
        required property string appId
        required property string name
        required property string description
        required property string iconName
        required property bool recommended
        required property bool isDefault
        required property bool firstInGroup
        required property bool lastInGroup
        width: listing.width
        height: slice.y + slice.height
        Controls.Label {
            id: heading
            visible: groupRow.firstInGroup
            y: groupRow.index > 0 ? root.inset : 0
            text: groupRow.recommended ? qsTr("Recommended") : qsTr("Other applications")
            color: HoloniightPalette.textSecondary
        }
        Item {
            id: slice
            width: parent.width
            y: groupRow.firstInGroup ? heading.y + heading.height + root.gap : 0
            height: row.y + row.height + (groupRow.lastInGroup ? frame.borderWidth : 0)
            // Clip only the adjoining frame ends, leaving keyboard feedback intact.
            Item {
                anchors.fill: parent
                clip: true
                HnSurfaceFrame {
                    id: frame
                    objectName: "appSection"
                    surfaceRole: HnSurfaceRole.Control
                    borderColor: HoloniightPalette.borderSubtle
                    width: parent.width
                    y: groupRow.firstInGroup ? 0 : -row.height
                    height: slice.height - y + (groupRow.lastInGroup ? 0 : row.height)
                }
            }
            HnListDelegate {
                id: row
                x: frame.borderWidth
                y: groupRow.firstInGroup ? frame.borderWidth : 0
                objectName: "appRow"
                dividerVisible: !keyboardCursor && !groupRow.lastInGroup
                width: frame.width - 2 * frame.borderWidth
                leftPadding: root.inset
                rightPadding: root.inset
                topPadding: root.gap + root.gap / 2
                bottomPadding: topPadding
                focusPolicy: Qt.NoFocus
                currentItemSelects: false
                highlighted: root.controller.selected === groupRow.appId
                keyboardCursor: groupRow.index === listing.currentIndex && listing.activeFocus && listing.HnInputInteraction.keyboardInput
                title: groupRow.name
                subtitle: groupRow.description
                subtitlePresentation: HnListDelegate.SingleLine
                trailingContent: groupRow.isDefault ? badge : null
                Component {
                    id: badge
                    HnSurfaceFrame {
                        implicitWidth: badgeLabel.implicitWidth + root.inset
                        implicitHeight: badgeLabel.implicitHeight + root.inset / 2
                        fillColor: row.highlighted ? HoloniightPalette.primary : HoloniightPalette.surface
                        borderColor: row.secondaryForeground
                        Controls.Label {
                            id: badgeLabel
                            anchors.centerIn: parent
                            text: qsTr("Default")
                            color: row.contentForeground
                        }
                    }
                }
                leadingContentAlignment: Qt.AlignVCenter
                leadingContent: HnIcon {
                    id: appIcon
                    size: 36
                    rendering: HnIcon.Original
                    readonly property string iconName: groupRow.iconName
                    readonly property string identity: groupRow.appId
                    onIdentityChanged: failedIcon = ""
                    onIconNameChanged: failedIcon = ""
                    property string failedIcon
                    onHasErrorChanged: {
                        if (hasError) {
                            const idAtFailure = identity;
                            const iconAtFailure = iconName;
                            Qt.callLater(() => {
                                if (identity === idAtFailure && iconName === iconAtFailure && hasError)
                                    failedIcon = iconAtFailure;
                            });
                        }
                    }
                    source: !iconName || failedIcon === iconName ? root.fallbackIcon : groupRow.iconName.startsWith("/") ? "file://" + groupRow.iconName : "image://icon/" + groupRow.iconName + "?revision=" + HnAppearance.revision + "&logicalSize=" + size
                }
                onClicked: {
                    listing.currentIndex = groupRow.index;
                    listing.forceActiveFocus(Qt.MouseFocusReason);
                    root.controller.select(groupRow.appId);
                }
                onDoubleClicked: listing.activate()
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: root.narrow ? root.gap : root.inset
        spacing: root.narrow ? root.gap : root.inset
        RowLayout {
            Layout.fillWidth: true
            spacing: root.inset
            HnIcon {
                id: headerIcon
                Layout.leftMargin: root.narrow ? 0 : root.gap
                objectName: "appHeaderIcon"
                size: root.narrow ? HnMetrics.controlHeight(HnControlSize.Normal) : HnMetrics.controlHeight(HnControlSize.Normal) + root.gap * 2
                source: "image://icon/holonight-shell?revision=" + HnAppearance.revision + "&logicalSize=" + size
                rendering: HnIcon.Original
            }
            ColumnLayout {
                spacing: root.gap / 2
                Layout.fillWidth: true
                Controls.Label {
                    text: root.title
                    font.bold: true
                    font.pointSize: HolonightTheme.bodySize * 1.5
                }
                Controls.Label {
                    visible: !root.narrow
                    text: qsTr("Choose an application to open this file.")
                    color: HoloniightPalette.textSecondary
                }
            }
            Item {
                Layout.fillWidth: true
            }
            HnIconButton {
                objectName: "appClose"
                icon.name: "window-close"
                Accessible.name: qsTr("Close")
                onClicked: root.controller.cancel()
            }
        }
        HnSeparator {
            Layout.fillWidth: true
        }

        Flickable {
            id: body
            objectName: "appContent"
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 0
            clip: true
            contentWidth: width
            contentHeight: content.height
            boundsBehavior: Flickable.StopAtBounds
            Controls.ScrollBar.vertical: Controls.ScrollBar {}

            GridLayout {
                id: content
                width: body.width
                height: Math.max(body.height, implicitHeight)
                columns: root.narrow ? 1 : 2
                columnSpacing: root.inset + root.gap
                rowSpacing: root.inset

                HnSurfaceFrame {
                    id: card
                    objectName: "appPreview"
                    surfaceRole: HnSurfaceRole.Card
                    Layout.fillWidth: root.narrow
                    Layout.preferredWidth: root.narrow ? body.width : Math.min(300, body.width * 0.34)
                    Layout.minimumWidth: 0
                    Layout.preferredHeight: facts.implicitHeight + root.inset * 2
                    Layout.fillHeight: !root.narrow
                    Layout.alignment: Qt.AlignTop
                    ColumnLayout {
                        id: facts
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.margins: root.inset
                        spacing: root.gap
                        Item {
                            id: artwork
                            readonly property int iconSize: Math.floor(Math.min(width, height))
                            Layout.fillWidth: true
                            Layout.preferredHeight: root.narrow ? 120 : width * 0.78
                            function requestSize(): void {
                                root.controller.preview.setRequestedSize(PreviewService.PreviewConsumer.Pane, Qt.size(width * root.devicePixelRatio, height * root.devicePixelRatio));
                            }
                            onWidthChanged: requestSize()
                            onHeightChanged: requestSize()
                            PreviewImageItem {
                                objectName: "appPreviewImage"
                                anchors.fill: parent
                                visible: root.controller.preview.hasImage
                                image: root.controller.preview.image
                                radius: HnAppearance.roundedRadius(HnSurfaceRole.Card, width, height, HnAppearance.revision)
                            }
                            Image {
                                id: fileIcon
                                objectName: "appFileIcon"
                                anchors.centerIn: parent
                                width: artwork.iconSize
                                height: width
                                visible: !root.controller.preview.hasImage && status === Image.Ready
                                fillMode: Image.PreserveAspectFit
                                sourceSize: Qt.size(artwork.iconSize, artwork.iconSize)
                                source: root.controller.preview.hasImage || artwork.iconSize <= 0 ? "" : "image://icon/" + root.controller.details.iconName + "?revision=" + HnAppearance.revision + "&logicalSize=" + artwork.iconSize
                            }
                            HnIcon {
                                objectName: "appFallbackIcon"
                                anchors.centerIn: parent
                                size: artwork.iconSize
                                visible: !root.controller.preview.hasImage && fileIcon.status === Image.Error
                                source: visible ? root.fallbackIcon : ""
                                normalColor: HoloniightPalette.textSecondary
                            }
                        }
                        Controls.Label {
                            Layout.fillWidth: true
                            textFormat: Text.PlainText
                            Layout.topMargin: root.gap
                            text: root.controller.details.name || ""
                            elide: Text.ElideMiddle
                            font.bold: true
                        }
                        Controls.Label {
                            Layout.fillWidth: true
                            text: root.controller.details.description || root.controller.preview.mimeTypeDescription
                            color: HoloniightPalette.textSecondary
                            visible: text.length > 0
                            elide: Text.ElideRight
                        }
                        Repeater {
                            model: [[qsTr("Size"), root.controller.details.size], [qsTr("Dimensions"), root.controller.preview.sourcePixelSize.width > 0 ? root.controller.preview.sourcePixelSize.width + " × " + root.controller.preview.sourcePixelSize.height : ""], [qsTr("Location"), root.controller.details.location], [qsTr("Modified"), root.controller.details.modified], [qsTr("Type"), root.controller.details.type || root.controller.preview.mimeType], [qsTr("Opens with"), root.controller.details.handler]]
                            delegate: RowLayout {
                                id: fact
                                required property var modelData
                                visible: !!modelData[1]
                                Layout.fillWidth: true
                                Controls.Label {
                                    Layout.preferredWidth: facts.width * 0.4
                                    text: fact.modelData[0]
                                    color: HoloniightPalette.textSecondary
                                    elide: Text.ElideRight
                                }
                                Controls.Label {
                                    Layout.fillWidth: true
                                    textFormat: Text.PlainText
                                    text: fact.modelData[1] || ""
                                    elide: Text.ElideMiddle
                                }
                            }
                        }
                    }
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: !root.narrow
                    Layout.alignment: Qt.AlignTop
                    spacing: root.inset
                    RowLayout {
                        spacing: root.inset
                        HnSearchField {
                            id: search
                            objectName: "appSearch"
                            Layout.fillWidth: true
                            placeholderText: qsTr("Search applications…")
                            onTextChanged: root.controller.filter(text, group.currentIndex)
                            onActiveFocusChanged: {
                                if (activeFocus && root.narrow)
                                    body.contentY = Math.min(card.height + root.inset, content.height - body.height);
                            }
                            Keys.onDownPressed: listing.forceActiveFocus(Qt.TabFocusReason)
                            onAccepted: listing.activate()
                        }
                        Controls.ComboBox {
                            id: group
                            Layout.maximumWidth: body.width * 0.44
                            model: [qsTr("All applications"), qsTr("Recommended"), qsTr("Other")]
                            onActivated: root.controller.filter(search.text, currentIndex)
                        }
                    }
                    ListView {
                        id: listing
                        objectName: "appList"
                        Layout.fillWidth: true
                        Layout.fillHeight: !root.narrow
                        Layout.preferredHeight: root.narrow ? 320 : 220
                        clip: true
                        focus: true
                        activeFocusOnTab: true
                        contentWidth: width
                        boundsBehavior: Flickable.StopAtBounds
                        model: root.controller.applications
                        delegate: AppRow {}
                        reuseItems: true
                        keyNavigationEnabled: false
                        function moveCursor(step: int): void {
                            if (count > 0) {
                                currentIndex = Math.max(0, Math.min(count - 1, currentIndex + step));
                                positionViewAtIndex(currentIndex, ListView.Contain);
                            }
                        }
                        function restoreCursor(): void {
                            currentIndex = count > 0 ? Math.max(0, root.controller.selectedRow) : -1;
                            if (currentIndex >= 0)
                                positionViewAtIndex(currentIndex, ListView.Contain);
                        }
                        Component.onCompleted: restoreCursor()
                        Connections {
                            target: root.controller
                            function onRowsChanged(): void {
                                listing.restoreCursor();
                            }
                        }
                        Keys.onUpPressed: moveCursor(-1)
                        Keys.onDownPressed: moveCursor(1)
                        Controls.ScrollBar.vertical: Controls.ScrollBar {}
                        function activate(): void {
                            if (currentIndex >= 0 && currentIndex < count) {
                                root.controller.selectRow(currentIndex);
                                root.controller.open(always.checked);
                            }
                        }
                        onActiveFocusChanged: {
                            if (activeFocus && root.narrow)
                                body.contentY = Math.max(0, content.height - body.height);
                        }
                        Keys.onReturnPressed: activate()
                        Keys.onEnterPressed: activate()
                        Keys.onSpacePressed: {
                            if (currentIndex >= 0)
                                root.controller.selectRow(currentIndex);
                        }
                    }
                    Controls.Label {
                        visible: listing.count === 0
                        text: qsTr("No matching applications")
                    }
                }
            }
        }
        Controls.Label {
            Layout.fillWidth: true
            visible: text.length > 0
            text: root.controller.error
            wrapMode: Text.WordWrap
            color: HoloniightPalette.error
        }
        GridLayout {
            Layout.fillWidth: true
            columns: width >= always.implicitWidth + actions.implicitWidth + columnSpacing ? 2 : 1
            columnSpacing: root.inset
            rowSpacing: root.gap
            Controls.CheckBox {
                id: always
                Layout.alignment: Qt.AlignVCenter
                objectName: "alwaysUse"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: qsTr("Always use this application")
                enabled: root.controller.canPersist
                onEnabledChanged: if (!enabled)
                    checked = false
            }
            RowLayout {
                id: actions
                Layout.alignment: Qt.AlignRight | Qt.AlignVCenter
                spacing: root.inset
                Controls.Button {
                    Layout.minimumWidth: root.narrow ? implicitWidth : HnMetrics.controlHeight(HnControlSize.Normal) * 3
                    text: qsTr("Cancel")
                    onClicked: root.controller.cancel()
                }
                Controls.Button {
                    objectName: "openApp"
                    Layout.minimumWidth: root.narrow ? implicitWidth : HnMetrics.controlHeight(HnControlSize.Normal) * 3
                    text: qsTr("Open")
                    highlighted: true
                    enabled: root.controller.canOpen
                    onClicked: root.controller.open(always.checked)
                }
            }
        }
    }
}
